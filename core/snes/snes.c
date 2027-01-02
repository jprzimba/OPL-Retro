/*
 * SNES core: bus and memory map, DMA/HDMA, frame timing, joypad and ROM
 * loader.  Everything that belongs to cpu65816.c, snes_ppu.c, spc700.c or
 * s_dsp.c lives in those files; the shared contract is snes_machine.h.
 *
 * Timing model (NTSC, 262 scanlines x 341 dots x 4 master cycles):
 *
 *   - The CPU runs in segments split at dot 0, the H-V timer IRQ dot, the
 *     start of H-Blank (dot 274) and the end of the scanline (dot 341).
 *     Each segment grants its master cycles as cpu.budget; DMA/HDMA/DRAM
 *     refresh charge cycles against that budget (bsnes style), the overflow
 *     is carried into the following segments so a large transfer stalls the
 *     CPU for as long as it really takes.
 *   - Visible scanlines 1..224 are rendered by the PPU at the start of the
 *     line, which is exactly the register state left by the previous line
 *     (including its H-Blank HDMA transfers and late CPU writes).
 *   - NMI is raised at scanline 225, the H/V timer IRQ at the programmed
 *     dot/line, HDMA runs once per visible line at dot 274 and the HDMA
 *     table is (re)loaded at scanline 0.
 */

#include "snes_machine.h"

#include <stddef.h>
#include <string.h>

SnesMachine g_snes;

uint8_t snes_prof_on;
uint32_t snes_prof_ppu;
uint32_t snes_prof_cpu;
uint32_t snes_prof_apu;

static inline uint32_t snes_core_cycles(void) {
#if defined(_EE)
	uint32_t v;

	__asm__ volatile("mfc0 %0, $9" : "=r"(v));
	return v;
#else
	return 0;
#endif
}

/* ---------------------------------------------------------------------- */
/* Local state                                                             */
/* ---------------------------------------------------------------------- */

/* Master cycles the CPU still owes to DMA/HDMA/DRAM refresh. */
static int32_t s_dma_debt;

/* 48 kHz output pair accumulator (snes_sound_generate). */
static uint64_t s_audio_acc;

/* Debug hook for the host harness; compiled out of normal builds. */
#ifdef SNES_BUS_TRACE
extern void snes_bus_trace_write(uint32_t address, uint8_t value);
#endif

/* Transfer unit size and B-bus offsets for DMA/HDMA modes 0..7, matching
 * bsnes (cpu/dma.cpp) and snes9x (dma.cpp). */
static const uint8_t s_unit_len[8] = { 1, 2, 2, 4, 4, 4, 2, 4 };
static const uint8_t s_unit_off[8][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 0, 0, 0 }, { 0, 0, 1, 1 }, { 0, 1, 2, 3 }, { 0, 1, 0, 1 }, { 0, 0, 0, 0 }, { 0, 0, 1, 1 } };

/* Address space classification (snes_classify return values). */
enum {
	C_NONE,
	C_WRAM,
	C_IO,
	C_PAD,
	C_CPU,
	C_DMA,
	C_SRAM,
	C_ROM
};

/* ---------------------------------------------------------------------- */
/* Cartridge mapping                                                       */
/* ---------------------------------------------------------------------- */

static int snes_rom_hit(uint32_t bank, uint32_t off) {
	/* LoROM: 00-3F,80-BF upper half; 40-7D,C0-FF full bank.
	 * HiROM: 00-3F,80-BF upper half; 40-7D,C0-FF full bank.
	 * Banks 7E/7F are WRAM and never reach this test. */
	if (bank & 0x40) {
		return 1;
	}
	return off >= 0x8000;
}

static int snes_sram_hit(uint32_t bank, uint32_t off) {
	if (!g_snes.has_sram) {
		return 0;
	}
	if (g_snes.lorom) {
		if (off >= 0x8000) {
			return 0;
		}
		if (bank <= 0x3F) {
			return off >= 0x6000;
		}
		if (bank >= 0x70 && bank <= 0x7D) {
			return 1;
		}
		if (bank >= 0xF0) {
			return 1;
		}
		return 0;
	}
	if (off < 0x6000 || off >= 0x8000) {
		return 0;
	}
	return (bank >= 0x20 && bank <= 0x3F) || (bank >= 0xA0 && bank <= 0xBF);
}

static uint32_t snes_rom_offset(uint32_t bank, uint32_t off) {
	uint32_t a;

	if (g_snes.lorom) {
		a = ((bank & 0x7Fu) << 15) | (off & 0x7FFFu);
	} else {
		a = ((bank & 0x3Fu) << 16) | (off & 0xFFFFu);
	}

	if (g_snes.rom_mask) {
		return a & g_snes.rom_mask;
	}
	if (a >= g_snes.rom_size) {
		a %= g_snes.rom_size;
	}
	return a;
}

static int snes_classify(uint32_t bank, uint32_t off) {
	if (bank == 0x7E || bank == 0x7F) {
		return C_WRAM;
	}

	if (bank > 0x3F && !(bank >= 0x80 && bank <= 0xBF)) {
		/* banks 40-7D and C0-FF: cartridge space only */
		if (snes_sram_hit(bank, off)) {
			return C_SRAM;
		}
		return snes_rom_hit(bank, off) ? C_ROM : C_NONE;
	}

	/* banks 00-3F and 80-BF: system area */
	if (off < 0x2000) {
		return C_WRAM;
	}
	if (off >= 0x2100 && off < 0x2200) {
		return C_IO;
	}
	if (off >= 0x4000 && off < 0x4200) {
		return C_PAD;
	}
	if (off >= 0x4200 && off < 0x4220) {
		return C_CPU;
	}
	if (off >= 0x4300 && off < 0x4380) {
		return C_DMA;
	}
	if (snes_sram_hit(bank, off)) {
		return C_SRAM;
	}
	return snes_rom_hit(bank, off) ? C_ROM : C_NONE;
}

static uint32_t snes_sram_offset(uint32_t off) {
	uint32_t mask = g_snes.sram_size - 1;
	return off & mask;
}

/* WRAM is 128 KB: bank 7E maps wram[0x0000-0xFFFF], bank 7F maps
 * wram[0x10000-0x1FFFF]; the 00-3F/80-BF:0000-1FFF window mirrors 7E. */
static uint32_t snes_wram_offset(uint32_t bank, uint32_t off) {
	return (bank == 0x7F) ? (0x10000u + off) : off;
}

/* ---------------------------------------------------------------------- */
/* Joypad ($4016/$4017)                                                    */
/* ---------------------------------------------------------------------- */

static uint8_t snes_pad_read(uint32_t off) {
	uint8_t v;

	if ((off != 0x4016) && (off != 0x4017)) {
		return g_snes.open_bus;
	}
	if (off == 0x4017) {
		/* no device on port 2: pins tied to ground */
		return (uint8_t)((g_snes.open_bus & 0xE0) | 0x1C);
	}
	if (g_snes.pad_strobe) {
		v = (uint8_t)((g_snes.pad_state >> 15) & 1);
	} else {
		v = (uint8_t)(g_snes.pad_shift & 1);
		g_snes.pad_shift = (uint16_t)((g_snes.pad_shift >> 1) | 0x8000);
	}
	return (uint8_t)((g_snes.open_bus & 0xFC) | v);
}

static void snes_pad_write(uint8_t value) {
	/* bit 0 of $4016 latches both ports; $4017 writes are ignored */
	if (value & 1) {
		g_snes.pad_strobe = 1;
		g_snes.pad_shift = g_snes.pad_state;
	} else if (g_snes.pad_strobe) {
		g_snes.pad_strobe = 0;
		g_snes.pad_shift = g_snes.pad_state;
	}
}

/* ---------------------------------------------------------------------- */
/* PPU / APU / WRAM ports ($2100-$21FF)                                    */
/* ---------------------------------------------------------------------- */

static uint8_t snes_io_read(uint32_t off) {
	if (off < 0x2140) {
		return ppu_read((uint8_t)(off & 0x3F));
	}
	if (off < 0x2180) {
		return apu_port_read((int)((off - 0x2140) & 3));
	}
	if (off == 0x2180) {
		uint8_t v = g_snes.wram[g_snes.wram_addr & 0x1FFFF];
		g_snes.wram_addr = (g_snes.wram_addr + 1) & 0x1FFFF;
		return v;
	}
	return g_snes.open_bus;
}

static void snes_io_write(uint32_t off, uint8_t value) {
	if (off < 0x2140) {
		ppu_write((uint8_t)(off & 0x3F), value);
		return;
	}
	if (off < 0x2180) {
		apu_port_write((int)((off - 0x2140) & 3), value);
		return;
	}
	switch (off) {
		case 0x2180:
			g_snes.wram[g_snes.wram_addr & 0x1FFFF] = value;
			g_snes.wram_addr = (g_snes.wram_addr + 1) & 0x1FFFF;
			break;
		case 0x2181:
			g_snes.wram_addr = (g_snes.wram_addr & 0x1FF00u) | value;
			break;
		case 0x2182:
			g_snes.wram_addr = (g_snes.wram_addr & 0x100FFu) | ((uint32_t)value << 8);
			break;
		case 0x2183:
			g_snes.wram_addr = (g_snes.wram_addr & 0x0FFFFu) | ((uint32_t)(value & 1) << 16);
			break;
		default:
			break;
	}
}

/* ---------------------------------------------------------------------- */
/* CPU I/O ($4200-$421F)                                                   */
/* ---------------------------------------------------------------------- */

static uint8_t snes_cpu_io_read(uint32_t off) {
	uint8_t ob = g_snes.open_bus;

	switch (off) {
		case 0x4210: { /* RDNMI */
			uint8_t v = (uint8_t)((ob & 0x70) | (g_snes.nmi_flag ? 0x80 : 0) | 0x01);
			g_snes.nmi_flag = 0;
			return v;
		}
		case 0x4211: { /* TIMEUP */
			uint8_t v = (uint8_t)((ob & 0x7F) | (g_snes.irq_flag ? 0x80 : 0));

			g_snes.irq_flag = 0;
			g_snes.cpu.irq_line = 0;
			return v;
		}
		case 0x4212: { /* HVBJOY */
			uint8_t v = (uint8_t)(ob & 0x3E);
			if (g_snes.joy_busy_until && g_snes.master_time < g_snes.joy_busy_until) {
				v |= 0x01;
			}
			if (g_snes.hdot >= SNES_HBLANK_DOT) {
				v |= 0x40;
			}
			if (g_snes.line >= SNES_VBLANK_LINE) {
				v |= 0x80;
			}
			return v;
		}
		case 0x4213:
			return ob;
		case 0x4214:
			return (uint8_t)(g_snes.rddiv >> 0);
		case 0x4215:
			return (uint8_t)(g_snes.rddiv >> 8);
		case 0x4216:
			return (uint8_t)(g_snes.rdmpy >> 0);
		case 0x4217:
			return (uint8_t)(g_snes.rdmpy >> 8);
		default:
			if (off >= 0x4218 && off <= 0x421F) {
				int idx = (int)((off - 0x4218) >> 1);
				return (uint8_t)(g_snes.joy[idx] >> ((off & 1) ? 8 : 0));
			}
			return ob;
	}
}

/* ---------------------------------------------------------------------- */
/* DMA engine                                                              */
/* ---------------------------------------------------------------------- */

/* The A-bus cannot access the B-bus or the CPU I/O registers. */
static int snes_dma_valid_a(uint32_t addr) {
	if ((addr & 0x40FF00u) == 0x2100u) {
		return 0;
	}
	if ((addr & 0x40FE00u) == 0x4000u) {
		return 0;
	}
	if ((addr & 0x40FFE0u) == 0x4200u) {
		return 0;
	}
	if ((addr & 0x40FF80u) == 0x4300u) {
		return 0;
	}
	return 1;
}

/* Transfers to $2180 from WRAM are ignored by the hardware. */
static int snes_dma_b_valid(uint32_t addr, uint8_t b8) {
	if (b8 != 0x80) {
		return 1;
	}
	if ((addr & 0xFE0000u) == 0x7E0000u) {
		return 0;
	}
	if ((addr & 0x40E000u) == 0) {
		return 0;
	}
	return 1;
}

static SNES_ALWAYSINLINE uint8_t snes_dma_a_read(uint32_t addr) {
	uint32_t bank = (addr >> 16) & 0xFFu;
	uint32_t off = addr & 0xFFFFu;

	if (bank == 0x7Eu || bank == 0x7Fu) {
		return g_snes.wram[((bank & 1u) << 16) | off];
	}
	if ((bank & 0x40u) == 0u && off < 0x2000u) {
		return g_snes.wram[off];
	}
	if (off >= 0x8000u && g_snes.rom && g_snes.rom_mask) {
		uint32_t a = g_snes.lorom ? (((bank & 0x7Fu) << 15) | (off & 0x7FFFu)) : (((bank & 0x3Fu) << 16) | off);

		return g_snes.rom[a & g_snes.rom_mask];
	}
	return snes_bus_read(addr);
}

static void snes_dma_write_b(uint32_t addr, uint8_t b8, uint8_t data) {
	if (b8 < 0x40u) {
		ppu_write(b8, data);
		return;
	}
	if (b8 < 0x80u) {
		apu_port_write((int)(b8 & 3u), data);
		return;
	}
	if (!snes_dma_b_valid(addr, b8)) {
		return;
	}
	snes_bus_write(0x2100u | b8, data);
}

static uint8_t snes_dma_read_b(uint32_t addr, uint8_t b8) {
	if (!snes_dma_b_valid(addr, b8)) {
		return 0;
	}
	return snes_bus_read(0x2100u | b8);
}

static void snes_dma_step(uint32_t* addr, int fixed, int decrement) {
	uint16_t off;

	if (fixed) {
		return;
	}
	off = (uint16_t)(*addr & 0xFFFF);
	off = decrement ? (uint16_t)(off - 1) : (uint16_t)(off + 1);
	*addr = (*addr & 0xFF0000u) | off;
}

/* Charges DMA/HDMA time to the running CPU segment, carrying any overflow
 * into the segments that follow so long transfers stall the CPU properly. */
static void snes_dma_charge(int32_t cost) {
	int32_t left = g_snes.cpu.budget;

	if (cost <= left) {
		g_snes.cpu.budget = left - cost;
		return;
	}
	s_dma_debt += cost - left;
	g_snes.cpu.budget = 0;
}

static uint32_t snes_dma_channel(int n) {
	uint8_t dmap = g_snes.dmap[n];
	int direction = (dmap & 0x80) != 0;
	int fixed = (dmap & 0x08) != 0;
	int decrement = (dmap & 0x10) != 0;
	int mode = dmap & 0x07;
	int len = s_unit_len[mode];
	int k = 0;
	uint32_t addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a1t[n];
	uint32_t count = g_snes.das[n];
	uint32_t i;
	uint8_t bbase = g_snes.bbad[n];

	if (count == 0) {
		count = 0x10000;
	}

	for (i = 0; i < count; i++) {
		uint8_t b8 = (uint8_t)(bbase + s_unit_off[mode][k]);

		if (!direction) {
			uint8_t data = snes_dma_valid_a(addr) ? snes_dma_a_read(addr) : 0;
			snes_dma_write_b(addr, b8, data);
		} else {
			uint8_t data = snes_dma_read_b(addr, b8);
			if (snes_dma_valid_a(addr)) {
				snes_bus_write(addr, data);
			}
		}

		snes_dma_step(&addr, fixed, decrement);
		g_snes.das[n] = (uint16_t)(g_snes.das[n] - 1);

		if (++k == len) {
			k = 0;
		}
	}
	return count;
}

static void snes_dma_run(uint8_t mask) {
	int32_t cost = 8; /* base cost of starting a GP-DMA */
	int n;

	for (n = 0; n < 8; n++) {
		if (!(mask & (1u << n))) {
			continue;
		}
		cost += 8; /* per channel setup */
		cost += (int32_t)(snes_dma_channel(n) * 16); /* 8 master per bus access */
	}
	snes_dma_charge(cost);
}

/* ---------------------------------------------------------------------- */
/* HDMA                                                                    */
/* ---------------------------------------------------------------------- */

/* Reads one byte from the HDMA table; returns the number of bytes read so
 * the caller can charge the bus time. */
static int snes_hdma_reload(int n) {
	uint32_t addr;
	uint8_t data;
	int reads = 1;

	if (!(g_snes.hdma_enable & (1u << n))) {
		return 0;
	}
	if (g_snes.hdma_completed[n]) {
		return 0;
	}

	addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a2a[n];
	data = snes_dma_valid_a(addr) ? snes_bus_read(addr) : 0;
	g_snes.a2a[n] = (uint16_t)(g_snes.a2a[n] + 1);

	if (data == 0) {
		/* terminate this channel until the next frame */
		g_snes.hdma_completed[n] = 1;
		g_snes.hdma_do_transfer[n] = 0;
		g_snes.hdma_line_count[n] = 0;
		g_snes.hdma_repeat[n] = 0;
		g_snes.ntrl[n] = 0;
		if (g_snes.dmap[n] & 0x40) {
			int others = 0;
			int m;

			for (m = n + 1; m < 8; m++) {
				if ((g_snes.hdma_enable & (1u << m)) && !g_snes.hdma_completed[m]) {
					others = 1;
				}
			}
			addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a2a[n];
			snes_dma_valid_a(addr) ? snes_bus_read(addr) : 0;
			g_snes.a2a[n] = (uint16_t)(g_snes.a2a[n] + 1);
			reads++;
			if (others) {
				addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a2a[n];
				snes_dma_valid_a(addr) ? snes_bus_read(addr) : 0;
				g_snes.a2a[n] = (uint16_t)(g_snes.a2a[n] + 1);
				reads++;
			}
		}
		return reads;
	}

	if (data == 0x80) {
		/* 01h..80h: one unit on the first line, then pause */
		g_snes.hdma_repeat[n] = 0;
		g_snes.hdma_line_count[n] = 128;
	} else {
		g_snes.hdma_repeat[n] = (data & 0x80) != 0;
		g_snes.hdma_line_count[n] = (uint8_t)(data & 0x7F);
	}
	g_snes.ntrl[n] = data;
	g_snes.hdma_do_transfer[n] = 1;

	if (g_snes.dmap[n] & 0x40) {
		uint8_t lo, hi;

		addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a2a[n];
		lo = snes_dma_valid_a(addr) ? snes_bus_read(addr) : 0;
		g_snes.a2a[n] = (uint16_t)(g_snes.a2a[n] + 1);
		addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a2a[n];
		hi = snes_dma_valid_a(addr) ? snes_bus_read(addr) : 0;
		g_snes.a2a[n] = (uint16_t)(g_snes.a2a[n] + 1);
		g_snes.das[n] = (uint16_t)(lo | ((uint16_t)hi << 8));
		reads += 2;
	}
	return reads;
}

/* HDMA table (re)load, once per frame at scanline 0. */
static void snes_hdma_setup(void) {
	int32_t cost = 8;
	int n;

	for (n = 0; n < 8; n++) {
		g_snes.hdma_completed[n] = 0;
		g_snes.hdma_do_transfer[n] = 0;
		g_snes.hdma_line_count[n] = 0;
		g_snes.a2a[n] = g_snes.a1t[n];
	}
	for (n = 0; n < 8; n++) {
		if (!(g_snes.hdma_enable & (1u << n))) {
			continue;
		}
		cost += 8;
		cost += snes_hdma_reload(n) * 8;
	}
	s_dma_debt += cost;
}

/* H-Blank transfer, once per visible scanline (lines 0..224). */
static void snes_hdma_run_line(void) {
	int32_t cost = 8;
	int n;

	for (n = 0; n < 8; n++) {
		int mode, len, k;
		uint8_t bbase;
		uint8_t dmap;

		if (!(g_snes.hdma_enable & (1u << n))) {
			continue;
		}
		if (g_snes.hdma_completed[n]) {
			continue;
		}

		dmap = g_snes.dmap[n];
		cost += 8;

		if (g_snes.hdma_do_transfer[n]) {
			mode = dmap & 0x07;
			len = s_unit_len[mode];
			bbase = g_snes.bbad[n];

			for (k = 0; k < len; k++) {
				uint8_t b8 = (uint8_t)(bbase + s_unit_off[mode][k]);
				uint32_t addr;

				if (dmap & 0x40) {
					addr = ((uint32_t)g_snes.dasb[n] << 16) | g_snes.das[n];
					g_snes.das[n] = (uint16_t)(g_snes.das[n] + 1);
				} else {
					addr = ((uint32_t)g_snes.a1b[n] << 16) | g_snes.a2a[n];
					g_snes.a2a[n] = (uint16_t)(g_snes.a2a[n] + 1);
				}

				if (!(dmap & 0x80)) {
					uint8_t data = snes_dma_valid_a(addr) ? snes_bus_read(addr) : 0;
					snes_dma_write_b(addr, b8, data);
				} else {
					uint8_t data = snes_dma_read_b(addr, b8);
					if (snes_dma_valid_a(addr)) {
						snes_bus_write(addr, data);
					}
				}
				cost += 16;
			}
		}

		/* advance one scanline: reload the table when the entry ends */
		if (g_snes.hdma_line_count[n] > 0) {
			g_snes.hdma_line_count[n]--;
		}
		g_snes.hdma_do_transfer[n] = g_snes.hdma_repeat[n];
		if (g_snes.hdma_line_count[n] == 0) {
			cost += snes_hdma_reload(n) * 8;
		}
	}
	s_dma_debt += cost;
}

/* ---------------------------------------------------------------------- */
/* DMA registers ($4300-$437F)                                             */
/* ---------------------------------------------------------------------- */

static uint8_t snes_dma_reg_read(uint32_t off) {
	int n = (int)((off >> 4) & 7);
	int r = (int)(off & 0x0F);

	if (r == 0x0F) {
		r = 0x0B;
	}
	switch (r) {
		case 0x00:
			return g_snes.dmap[n];
		case 0x01:
			return g_snes.bbad[n];
		case 0x02:
			return (uint8_t)(g_snes.a1t[n] >> 0);
		case 0x03:
			return (uint8_t)(g_snes.a1t[n] >> 8);
		case 0x04:
			return g_snes.a1b[n];
		case 0x05:
			return (uint8_t)(g_snes.das[n] >> 0);
		case 0x06:
			return (uint8_t)(g_snes.das[n] >> 8);
		case 0x07:
			return g_snes.dasb[n];
		case 0x08:
			return (uint8_t)(g_snes.a2a[n] >> 0);
		case 0x09:
			return (uint8_t)(g_snes.a2a[n] >> 8);
		case 0x0A:
			return g_snes.ntrl[n];
		default:
			return g_snes.open_bus;
	}
}

static void snes_dma_reg_write(uint32_t off, uint8_t value) {
	int n = (int)((off >> 4) & 7);
	int r = (int)(off & 0x0F);

	if (r == 0x0F) {
		r = 0x0B;
	}
	switch (r) {
		case 0x00:
			g_snes.dmap[n] = value;
			break;
		case 0x01:
			g_snes.bbad[n] = value;
			break;
		case 0x02:
			g_snes.a1t[n] = (uint16_t)((g_snes.a1t[n] & 0xFF00) | value);
			break;
		case 0x03:
			g_snes.a1t[n] = (uint16_t)((g_snes.a1t[n] & 0x00FF) | ((uint16_t)value << 8));
			break;
		case 0x04:
			g_snes.a1b[n] = value;
			break;
		case 0x05:
			g_snes.das[n] = (uint16_t)((g_snes.das[n] & 0xFF00) | value);
			break;
		case 0x06:
			g_snes.das[n] = (uint16_t)((g_snes.das[n] & 0x00FF) | ((uint16_t)value << 8));
			break;
		case 0x07:
			g_snes.dasb[n] = value;
			break;
		case 0x08:
			g_snes.a2a[n] = (uint16_t)((g_snes.a2a[n] & 0xFF00) | value);
			break;
		case 0x09:
			g_snes.a2a[n] = (uint16_t)((g_snes.a2a[n] & 0x00FF) | ((uint16_t)value << 8));
			break;
		case 0x0A:
			g_snes.ntrl[n] = value;
			break;
		default:
			break;
	}
}

/* ---------------------------------------------------------------------- */
/* CPU I/O write ($4200-$421F)                                             */
/* ---------------------------------------------------------------------- */

static void snes_cpu_io_write(uint32_t off, uint8_t value) {
	switch (off) {
		case 0x4200: /* NMITIMEN */
			g_snes.nmitimen = value;
			if ((value & 0x80) && g_snes.nmi_flag) {
				g_snes.cpu.nmi_pending = 1;
			}
			if (!(value & 0x30)) {
				g_snes.irq_flag = 0;
				g_snes.cpu.irq_line = 0;
			}
			if (!(value & 0x01)) {
				g_snes.joy_busy_until = 0;
			}
			break;
		case 0x4201: /* WRIO (light gun latch not implemented) */
			break;
		case 0x4202: /* WRMPYA */
			g_snes.wrmpya = value;
			break;
		case 0x4203: /* WRMPYB */
			g_snes.wrmpyb = value;
			g_snes.rdmpy = (uint16_t)(g_snes.wrmpya * g_snes.wrmpyb);
			break;
		case 0x4204: /* WRDIVL */
			g_snes.wrdiv = (uint16_t)((g_snes.wrdiv & 0xFF00) | value);
			break;
		case 0x4205: /* WRDIVH */
			g_snes.wrdiv = (uint16_t)((g_snes.wrdiv & 0x00FF) | ((uint16_t)value << 8));
			break;
		case 0x4206: /* WRDIVB */
			g_snes.wrdivb = value;
			if (value == 0) {
				g_snes.rddiv = 0xFFFF;
				g_snes.rdmpy = g_snes.wrdiv;
			} else {
				g_snes.rddiv = (uint16_t)(g_snes.wrdiv / value);
				g_snes.rdmpy = (uint16_t)(g_snes.wrdiv % value);
			}
			break;
		case 0x4207: /* HTIMEL (in dots) */
			g_snes.htime = (uint16_t)((g_snes.htime & 0x100) | value);
			break;
		case 0x4208: /* HTIMEH */
			g_snes.htime = (uint16_t)((g_snes.htime & 0x0FF) | ((value & 1) << 8));
			break;
		case 0x4209: /* VTIMEL (in scanlines) */
			g_snes.vtime = (uint16_t)((g_snes.vtime & 0x100) | value);
			break;
		case 0x420A: /* VTIMEH */
			g_snes.vtime = (uint16_t)((g_snes.vtime & 0x0FF) | ((value & 1) << 8));
			break;
		case 0x420B: /* MDMAEN */
			snes_dma_run(value);
			break;
		case 0x420C: /* HDMAEN */
			g_snes.hdma_enable = value;
			break;
		case 0x420D: /* MEMSEL */
			g_snes.memsel = value;
			cpu65816_memsel_changed();
			break;
		default:
			break;
	}
}

/* ---------------------------------------------------------------------- */
/* Bus                                                                     */
/* ---------------------------------------------------------------------- */

uint8_t snes_bus_read(uint32_t address) {
	uint32_t bank = (address >> 16) & 0xFF;
	uint32_t off = address & 0xFFFF;
	uint8_t v;

	switch (snes_classify(bank, off)) {
		case C_WRAM:
			v = g_snes.wram[snes_wram_offset(bank, off)];
			break;
		case C_IO:
			v = snes_io_read(off);
			break;
		case C_PAD:
			v = snes_pad_read(off);
			break;
		case C_CPU:
			v = snes_cpu_io_read(off);
			break;
		case C_DMA:
			v = snes_dma_reg_read(off);
			break;
		case C_SRAM:
			v = g_snes.sram[snes_sram_offset(off)];
			break;
		case C_ROM:
			v = g_snes.rom[snes_rom_offset(bank, off)];
			break;
		default:
			v = g_snes.open_bus;
			break;
	}

	g_snes.open_bus = v;
	return v;
}

void snes_bus_write(uint32_t address, uint8_t value) {
	uint32_t bank = (address >> 16) & 0xFF;
	uint32_t off = address & 0xFFFF;

	switch (snes_classify(bank, off)) {
		case C_WRAM:
			g_snes.wram[snes_wram_offset(bank, off)] = value;
			break;
		case C_IO:
			snes_io_write(off, value);
			break;
		case C_PAD:
			if (off == 0x4016) {
				snes_pad_write(value);
			}
			break;
		case C_CPU:
			snes_cpu_io_write(off, value);
			break;
		case C_DMA:
			snes_dma_reg_write(off, value);
			break;
		case C_SRAM:
			g_snes.sram[snes_sram_offset(off)] = value;
			break;
		default:
			break;
	}
#ifdef SNES_BUS_TRACE
	snes_bus_trace_write(address, value);
#endif
}

/* ---------------------------------------------------------------------- */
/* Frame timing                                                            */
/* ---------------------------------------------------------------------- */

/* Dot at which the H/V timer IRQ fires on this scanline, or
 * SNES_DOTS_PER_LINE when the timer is not armed for it. */
static uint32_t snes_line_irq_dot(uint32_t line) {
	int h = (g_snes.nmitimen & 0x10) != 0;
	int v = (g_snes.nmitimen & 0x20) != 0;

	if (!h && !v) {
		return SNES_DOTS_PER_LINE;
	}
	if (h && !v) {
		return (g_snes.htime < SNES_DOTS_PER_LINE) ? g_snes.htime : SNES_DOTS_PER_LINE;
	}
	if (!h && v) {
		return (line == g_snes.vtime) ? 0 : SNES_DOTS_PER_LINE;
	}
	if (line == g_snes.vtime && g_snes.htime < SNES_DOTS_PER_LINE) {
		return g_snes.htime;
	}
	return SNES_DOTS_PER_LINE;
}

/* Segment boundaries inside one scanline: 0, the IRQ dot, H-Blank and the
 * auto-joypad start on the first V-Blank line, then the end of the line. */
static int snes_line_bounds(uint32_t line, uint32_t irq_dot, uint32_t* b) {
	int n = 0;
	int i, j;
	uint32_t prev;

	b[n++] = 0;
	if (line == SNES_VBLANK_LINE && (g_snes.nmitimen & 0x01)) {
		b[n++] = 33;
	}
	if (irq_dot < SNES_DOTS_PER_LINE) {
		b[n++] = irq_dot;
	}
	b[n++] = SNES_HBLANK_DOT;
	b[n++] = SNES_DOTS_PER_LINE;

	for (i = 1; i < n; i++) {
		uint32_t v = b[i];

		for (j = i - 1; j >= 0 && b[j] > v; j--) {
			b[j + 1] = b[j];
		}
		b[j + 1] = v;
	}

	j = 0;
	prev = 0xFFFFFFFFu;
	for (i = 0; i < n; i++) {
		if (b[i] != prev) {
			prev = b[i];
			b[j++] = b[i];
		}
	}
	return j;
}

/* Events that happen at the start of a segment. */
static void snes_line_events(uint32_t line, uint32_t dot, uint32_t irq_dot) {
	if (line == 0 && dot == 0) {
		snes_hdma_setup();
	}

	if (line == SNES_VBLANK_LINE && dot == 0) {
		/* the NMI flag is set on entering V-Blank whether or not NMI is
		 * enabled; the CPU only sees an edge when NMITIMEN.7 is set */
		g_snes.nmi_flag = 1;
		if (g_snes.nmitimen & 0x80) {
			g_snes.cpu.nmi_pending = 1;
		}
	}

	if (line == SNES_VBLANK_LINE && dot == 33 && (g_snes.nmitimen & 0x01)) {
		/* auto-joypad polling starts 33 dots into the first V-Blank line
		 * and takes 4224 master cycles (bsnes joypadEdge) */
		g_snes.joy[0] = 0;
		g_snes.joy[1] = 0;
		g_snes.joy[2] = 0;
		g_snes.joy[3] = 0;
		g_snes.joy_busy_until = g_snes.master_time + 4224;
	}

	if (irq_dot < SNES_DOTS_PER_LINE && dot == irq_dot) {
		g_snes.irq_flag = 1;
		g_snes.cpu.irq_line = 1;
	}

	if (dot == SNES_HBLANK_DOT && line < SNES_VBLANK_LINE) {
		snes_hdma_run_line();
	}
}

static void snes_run_scanline(uint32_t line) {
	uint32_t bounds[8];
	uint32_t irq_dot;
	int nb;
	int i;

	g_snes.line = line;

	/* The PPU renders scanline N from the register state left by scanline
	 * N-1, so a visible line captures its register state as soon as it
	 * begins; with no mid-frame VRAM/OAM/CGRAM writes the actual rendering
	 * is batched at the start of VBlank (ppu_defer_vblank) so the CPU/APU
	 * and PPU caches are not thrashed on every scanline. */
	if (line >= 1 && line <= SNES_VISIBLE_H && g_snes.fb) {
		if (snes_prof_on) {
			uint32_t t0 = snes_core_cycles();

			ppu_line_begin((int)(line - 1));
			snes_prof_ppu += snes_core_cycles() - t0;
		} else {
			ppu_line_begin((int)(line - 1));
		}
	}
	if (line == SNES_VBLANK_LINE && g_snes.fb) {
		if (snes_prof_on) {
			uint32_t t0 = snes_core_cycles();

			ppu_defer_vblank();
			snes_prof_ppu += snes_core_cycles() - t0;
		} else {
			ppu_defer_vblank();
		}
	}

	/* DRAM refresh stalls the CPU once per scanline (bsnes: 5 x 8 cycles). */
	s_dma_debt += 40;

	irq_dot = snes_line_irq_dot(line);
	nb = snes_line_bounds(line, irq_dot, bounds);

	for (i = 0; i + 1 < nb; i++) {
		uint32_t d0 = bounds[i];
		uint32_t d1 = bounds[i + 1];
		int32_t seg = (int32_t)((d1 - d0) * SNES_DOT_CYCLES);
		int32_t budget;

		g_snes.hdot = d0;
		snes_line_events(line, d0, irq_dot);

		budget = seg - s_dma_debt;
		if (budget < 0) {
			s_dma_debt = -budget;
			budget = 0;
		} else {
			s_dma_debt = 0;
		}

		g_snes.cpu.budget = budget;
		g_snes.cpu_budget = budget;
		if (snes_prof_on) {
			uint32_t t0 = snes_core_cycles();

			cpu65816_run();
			snes_prof_cpu += snes_core_cycles() - t0;
		} else {
			cpu65816_run();
		}

		g_snes.master_time += (uint64_t)seg;

		/* auto-joypad result latch */
		if (g_snes.joy_busy_until && g_snes.master_time >= g_snes.joy_busy_until) {
			g_snes.joy[0] = (uint16_t)((g_snes.pad_state & 0xFFF0u) | SNES_PAD_ID);
			g_snes.joy_busy_until = 0;
		}
	}

	g_snes.hdot = SNES_DOTS_PER_LINE;
}

void snes_run_frame(uint16_t* framebuffer, int stride) {
	uint32_t line;

	if (!g_snes.rom) {
		return;
	}

	g_snes.fb = framebuffer;
	g_snes.fb_stride = stride;
	ppu_frame_begin();
	ppu_defer_begin_frame();

	for (line = 0; line < SNES_LINES_PER_FRAME; line++) {
		snes_run_scanline(line);
	}
	/* The APU only needs to keep up at port accesses (apu_port_read/write
	 * sync) and for audio output; syncing once per frame keeps the SPC700
	 * and S-DSP code out of the per-scanline instruction working set.
	 * apu_sync_force() bypasses the small-delta threshold so the frame's
	 * trailing master time is always processed before audio is generated. */
	if (snes_prof_on) {
		uint32_t t0 = snes_core_cycles();

		apu_sync_force();
		apu_flush_dsp();
		snes_prof_apu += snes_core_cycles() - t0;
	} else {
		apu_sync_force();
		apu_flush_dsp();
	}
}

void snes_set_pad(uint16_t buttons) {
	g_snes.pad_state = buttons;
}

/* ---------------------------------------------------------------------- */
/* Audio output (32 kHz ring -> 48 kHz stereo)                             */
/* ---------------------------------------------------------------------- */

static int snes_ring_pop(int16_t* out) {
	SnesApu* apu = &g_snes.apu;

	if (apu->ring_r == apu->ring_w) {
		return 0;
	}
	out[0] = apu->ring[(apu->ring_r << 1)];
	out[1] = apu->ring[(apu->ring_r << 1) + 1];
	apu->ring_r = (apu->ring_r + 1) & (SNES_AUDIO_RING_PAIRS - 1);
	return 1;
}

static int16_t snes_mix3(int32_t a, int32_t b) {
	/* (a + 2b) / 3 with round-to-nearest */
	int32_t v = a + 2 * b;

	v = (v >= 0) ? (v + 1) / 3 : (v - 1) / 3;
	if (v > 32767) {
		v = 32767;
	}
	if (v < -32768) {
		v = -32768;
	}
	return (int16_t)v;
}

uint32_t snes_sound_generate(int16_t* out, uint32_t max_pairs) {
	uint64_t want;
	uint32_t n;
	uint32_t produced;
	int dry = 0;

	/* Exact 48 kHz pair count for one video frame:
	 * 48000 * (262 * 1364) / 21477272 = 798.68 pairs (798/799). */
	s_audio_acc += 48000ull * (uint64_t)(SNES_LINES_PER_FRAME * SNES_SCANLINE_CYCLES);
	want = s_audio_acc / SNES_MASTER_CLOCK;
	if (want > (uint64_t)max_pairs) {
		want = (uint64_t)max_pairs;
	}
	n = (uint32_t)want;

	/* 3:2 resampling: every two input pairs produce three output pairs.
	 *   o3m   = sa
	 *   o3m+1 = (sa + 2*sb) / 3
	 *   o3m+2 = (2*sa + sb) / 3
	 */
	while ((n > 0) && !dry) {
		switch (g_snes.rs_state) {
			case 0:
				if (!snes_ring_pop(g_snes.rs_in)) {
					dry = 1;
					break;
				}
				g_snes.rs_state = 1;
				break;
			case 1:
				if (!snes_ring_pop(g_snes.rs_next)) {
					dry = 1;
					break;
				}
				out[0] = g_snes.rs_in[0];
				out[1] = g_snes.rs_in[1];
				out += 2;
				n--;
				g_snes.rs_state = 2;
				break;
			case 2:
				out[0] = snes_mix3(g_snes.rs_in[0], g_snes.rs_next[0]);
				out[1] = snes_mix3(g_snes.rs_in[1], g_snes.rs_next[1]);
				out += 2;
				n--;
				g_snes.rs_state = 3;
				break;
			default: {
				/* Third output of the 3:2 group: one third of the way from
				 * the previous lookahead pair (rs_next) to the next input
				 * pair, which becomes the next rs_in. */
				if (!snes_ring_pop(g_snes.rs_in)) {
					dry = 1;
					break;
				}
				out[0] = snes_mix3(g_snes.rs_in[0], g_snes.rs_next[0]);
				out[1] = snes_mix3(g_snes.rs_in[1], g_snes.rs_next[1]);
				out += 2;
				n--;
				g_snes.rs_state = 1;
				break;
			}
		}
	}

	/* Only charge what was actually emitted: when the ring runs dry the
	 * shortfall stays scheduled and is delivered by the next call. */
	produced = (uint32_t)(want - n);
	s_audio_acc -= (uint64_t)produced * SNES_MASTER_CLOCK;
	if (s_audio_acc > 4ull * 48000ull * (uint64_t)(SNES_LINES_PER_FRAME * SNES_SCANLINE_CYCLES)) {
		s_audio_acc = 48000ull * (uint64_t)(SNES_LINES_PER_FRAME * SNES_SCANLINE_CYCLES);
	}
	return produced;
}

/* ---------------------------------------------------------------------- */
/* Reset and ROM loading                                                   */
/* ---------------------------------------------------------------------- */

void snes_machine_reset(void) {
	/* Cartridge and framebuffer survive a reset; SRAM is battery backed. */
	uint8_t* rom = g_snes.rom;
	uint32_t rom_size = g_snes.rom_size;
	uint32_t rom_mask = g_snes.rom_mask;
	uint8_t lorom = g_snes.lorom;
	uint8_t has_sram = g_snes.has_sram;
	uint32_t sram_size = g_snes.sram_size;
	uint16_t* fb = g_snes.fb;
	int fb_stride = g_snes.fb_stride;

	memset(&g_snes, 0, offsetof(SnesMachine, sram));
	memset((uint8_t*)&g_snes + offsetof(SnesMachine, wram), 0, sizeof(SnesMachine) - offsetof(SnesMachine, wram));

	g_snes.rom = rom;
	g_snes.rom_size = rom_size;
	g_snes.rom_mask = rom_mask;
	g_snes.lorom = lorom;
	g_snes.has_sram = has_sram;
	g_snes.sram_size = sram_size;
	g_snes.fb = fb;
	g_snes.fb_stride = fb_stride;

	/* power-on values of the H/V timers: out of range, so no spurious IRQ */
	g_snes.htime = 0x1FF;
	g_snes.vtime = 0x1FF;

	s_dma_debt = 0;

	ppu_reset();
	spc_reset();
	dsp_reset();
	cpu65816_reset();
}

static int snes_rom_score(const uint8_t* rom, uint32_t size, uint32_t hdr, uint32_t vec, int want) {
	int score = 0;
	int i;
	uint8_t mode;
	uint16_t reset;

	if (hdr + 0x30 > size || vec + 4 > size) {
		return -100;
	}

	mode = rom[hdr + 0x15] & 0x0F;
	if (mode == 0x0 || mode == 0x2 || mode == 0xA) {
		score += (want == 0) ? 3 : -3;
	} else if (mode == 0x1 || mode == 0x3 || mode == 0x5) {
		score += (want == 1) ? 3 : -3;
	}

	/* checksum complement pair */
	if ((uint8_t)(rom[hdr + 0x1C] + rom[hdr + 0x1D]) == 0xFF && (uint8_t)(rom[hdr + 0x1E] + rom[hdr + 0x1F]) == 0xFF) {
		score += 2;
	}

	/* the reset vector must point into the upper half of bank 0 */
	reset = (uint16_t)(rom[vec] | ((uint16_t)rom[vec + 1] << 8));
	if (reset >= 0x8000) {
		score += 2;
	}

	/* the 21 byte title should be printable */
	for (i = 0; i < 21; i++) {
		uint8_t c = rom[hdr + i];

		if (c < 0x20 || c > 0x7E) {
			score -= 1;
			break;
		}
	}
	return score;
}

const char* snes_load_rom(const uint8_t* data, uint32_t size) {
	const uint8_t* rom = data;
	int lo_score, hi_score;
	int lorom;
	uint32_t hdr;
	uint8_t sram_hdr;
	uint32_t pot = 1;

	if (!data || size < 0x8000) {
		return "ROM image is too small";
	}
	if (size > SNES_MAX_ROM_SIZE) {
		return "ROM image is too large";
	}

	/* strip an optional 512 byte copier header */
	if ((size % 0x8000u) == 512u) {
		rom += 512;
		size -= 512;
	}
	if (size < 0x8000) {
		return "ROM image is too small";
	}

	lo_score = snes_rom_score(rom, size, 0x7FC0, 0x7FFC, 0);
	hi_score = snes_rom_score(rom, size, 0xFFC0, 0xFFFC, 1);
	lorom = (lo_score >= hi_score);
	hdr = lorom ? 0x7FC0 : 0xFFC0;

	/* SRAM size byte: 0 = none, n -> 2^(n+10) bytes (max 32 KB) */
	sram_hdr = rom[hdr + 0x18];
	if (sram_hdr > 5) {
		sram_hdr = 0;
	}

	while (pot < size && pot < 0x800000u) {
		pot <<= 1;
	}
	if (pot > size) {
		pot >>= 1;
	}

	g_snes.rom = (uint8_t*)(uintptr_t)rom;
	g_snes.rom_size = size;
	g_snes.rom_mask = (pot == size) ? (size - 1) : 0;
	g_snes.lorom = lorom ? 1 : 0;
	g_snes.has_sram = sram_hdr ? 1 : 0;
	g_snes.sram_size = sram_hdr ? (1u << (sram_hdr + 10)) : 0;

	memset(g_snes.sram, 0, sizeof(g_snes.sram));

	snes_machine_reset();
	return NULL;
}
