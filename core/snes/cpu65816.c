/*
 * cpu65816.c - 65C816 CPU interpreter for the OPL SNES core.
 *
 * Implements the full 256-opcode instruction set in both emulation and
 * native mode: M/X width handling, direct page / indirect / long /
 * stack-relative addressing, block move (MVN/MVP), REP/SEP, XCE, decimal
 * ADC/SBC, and the IRQ/NMI/BRK/COP/RESET exception vectors.
 *
 * All memory access goes through snes_bus_read()/snes_bus_write() with a
 * full 24-bit address; no direct RAM access, no allocation, no floating
 * point.  State lives in g_snes.cpu (plus the private E-flag byte below).
 *
 * ---------------------------------------------------------------------------
 * Cycle model (deliberate approximation of real 65816 timing)
 * ---------------------------------------------------------------------------
 * An instruction costs  (internal cycles) x 6  master cycles when it runs
 * from FastROM memory, or  x 8  otherwise.  FastROM means $420D (memsel)
 * set and the opcode's bank (PBR) in 40-7D or 80-FF - a per-PC-bank
 * approximation of the real wait-state system (also listed as a known
 * limitation in README.md).
 *
 * Internal cycle counts come from the no$nsx/fullsnes opcode tables
 * (8-bit data, 8-bit index, direct page aligned).  Modifiers:
 *   +1  M=0 (16-bit data operand, including immediates);
 *   +1  X=0 for index-width operations (LDX/LDY/STX/STY/CPX/CPY,
 *       PHX/PHY/PLX/PLY and index immediates);
 *   +1  (D & 0xFF) != 0 for direct-page operands;
 *   +2  M=0 for 16-bit read-modify-write (four data bytes touched);
 *   +1  flat "slow path" penalty for read instructions that end in a read
 *       from absolute,X / absolute,Y / (dp),Y / [dp],Y / long,X - the
 *       classic 65816 penalty for those modes.  Real hardware conditions
 *       the extra cycle on the *data* address crossing a page / the index
 *       width / the data region's wait state; we charge a flat +1 instead
 *       (bounded error: one internal cycle, i.e. 6-8 master cycles, on
 *       those reads only);
 *   +1  for dp,X / (dp),X when the low-byte index addition wraps a page
 *       (simplified page-cross model - real hardware folds this into the
 *       rules above rather than charging it separately).
 * Branches: 2 not taken, 3 taken, +1 taken in emulation mode across a
 * page boundary.  Exception entry: 7 cycles in emulation mode, 8 native.
 *
 * The E (emulation) flag has no field in Cpu65816 (the contract header is
 * fixed and every bit of `p` is a status flag), so it is kept in this
 * file's private byte, cleared by cpu65816_reset().  Nothing outside this
 * file observes it.
 */

#include "snes_machine.h"

/* Emulation mode (E): 1 = 6502 emulation mode, 0 = native mode. */
static uint8_t s_emulation;
/* Cached result of bank_is_fast(cpu.pbr); updated whenever PBR or MEMSEL
 * changes so the interpreter does not recompute it per instruction. */
static int s_fast;

/* Cycle modifier bits (table entries; interpreted only for operand modes). */
#define CY_M16 0x01u /* +1 when M = 0 (16-bit data)                   */
#define CY_X16 0x02u /* +1 when X = 0 (16-bit index)                   */
#define CY_DPR 0x04u /* +1 when the direct page is not 256-byte aligned */
#define CY_SLOW 0x08u /* +1 slow-path penalty on indexed/indirect reads  */
#define CY_PG 0x10u /* +1 when the dp,X / (dp),X index wraps a page    */
#define CY_M2 0x20u /* +2 when M = 0 (16-bit read-modify-write)        */

/* Addressing modes.  Memory modes start at AM_DP (they resolve an
 * effective address before dispatch); the others are handled by their
 * instruction. */
enum {
	AM_IMP = 0,
	AM_IMM_M, /* #imm, M width  */
	AM_IMM_X, /* #imm, X width  */
	AM_REL, /* branch         */
	AM_RELL, /* BRL            */
	AM_DP,
	AM_DPX,
	AM_DPY,
	AM_ABS,
	AM_ABSX,
	AM_ABSY,
	AM_INDX, /* (dp,X)         */
	AM_INDY, /* (dp),Y         */
	AM_IND, /* (dp)           */
	AM_LIND, /* [dp]           */
	AM_LINDY, /* [dp],Y         */
	AM_SR, /* sr,S           */
	AM_SRY, /* (sr,S),Y       */
	AM_LONG,
	AM_LONGX
};

#define AM_MEM_FIRST AM_DP

/* Operation codes for the 256-entry decode table. */
enum {
	K_ORA,
	K_AND,
	K_EOR,
	K_ADC,
	K_SBC,
	K_CMP,
	K_LDA,
	K_BIT,
	K_LDX,
	K_LDY,
	K_STX,
	K_STY,
	K_CPX,
	K_CPY,
	K_STA,
	K_STZ,
	K_ASL,
	K_LSR,
	K_ROL,
	K_ROR,
	K_INC,
	K_DEC,
	K_TSB,
	K_TRB,
	K_FLAG,
	K_XFER,
	K_PUSH,
	K_PULL,
	K_REP,
	K_COND,
	K_BRA,
	K_BRL,
	K_JMP,
	K_JML,
	K_JMPI,
	K_JMPX,
	K_JMPL,
	K_JSR,
	K_JSL,
	K_JSRX,
	K_RTS,
	K_RTL,
	K_RTI,
	K_BRK,
	K_MVN,
	K_PEA,
	K_PEI,
	K_PER,
	K_XBA,
	K_XCE,
	K_WAI,
	K_STP,
	K_NOP,
	K_WDM
};

typedef struct {
	uint8_t mode; /* AM_*                                              */
	uint8_t kind; /* K_*                                               */
	uint8_t cycles; /* base internal cycles (8-bit data/index, D aligned) */
	uint8_t cf; /* CY_* bits, or sub-code for implied/branch kinds    */
} Op;

/* Conditional branch condition codes stored in Op.cf (BPL..BEQ). */
enum { COND_BPL = 0,
	   COND_BMI,
	   COND_BVC,
	   COND_BVS,
	   COND_BCC,
	   COND_BCS,
	   COND_BNE,
	   COND_BEQ };

static const uint8_t s_cond_mask[8] = {
	F65816_N, F65816_N, F65816_V, F65816_V,
	F65816_C, F65816_C, F65816_Z, F65816_Z
};

/* ---------------------------------------------------------------------- */
/* Flag helpers                                                            */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE void set_nz8(uint8_t v) {
	uint8_t p = (uint8_t)(g_snes.cpu.p & ~(F65816_N | F65816_Z));

	p |= (uint8_t)(v & F65816_N);
	p |= (uint8_t)((uint8_t)(v == 0) << 1); /* F65816_Z == 0x02 */
	g_snes.cpu.p = p;
}

static SNES_ALWAYSINLINE void set_nz16(uint16_t v) {
	uint8_t p = (uint8_t)(g_snes.cpu.p & ~(F65816_N | F65816_Z));

	p |= (uint8_t)((v >> 8) & F65816_N);
	p |= (uint8_t)((uint8_t)(v == 0) << 1);
	g_snes.cpu.p = p;
}

/* While the X flag is set the high bytes of X and Y read as zero. */
static SNES_ALWAYSINLINE void fix_index(void) {
	if (g_snes.cpu.p & F65816_X) {
		g_snes.cpu.x &= 0xFFu;
		g_snes.cpu.y &= 0xFFu;
	}
}

/* M and X always read as 1 in emulation mode. */
static SNES_ALWAYSINLINE void fix_emu_p(void) {
	if (s_emulation) {
		g_snes.cpu.p |= (F65816_M | F65816_X);
	}
}

/* ---------------------------------------------------------------------- */
/* Bus and program fetch                                                   */
/* ---------------------------------------------------------------------- */

/* Per-bank mapping for the 24-bit SNES address space.  Each 64 KB bank is
 * represented by one pointer (256 pointers = 1 KB total) so the mapping
 * stays resident in the EE's 8 KB data cache, unlike a page table.  Banks
 * that mix memory types (system banks 00-3F/80-BF and SRAM banks) also use
 * the system-region fast checks below; anything else falls back to the
 * exact bus path. */
static uint8_t* s_rom_bank[256];
static uint32_t s_rom_index_mask;
static uint8_t* s_pbr_ptr;
static uint32_t s_pbr_mask;
static uint32_t s_pbr_min;

static int cpu_sram_hit(uint8_t bank, uint32_t off) {
	if (!g_snes.has_sram) {
		return 0;
	}
	if (g_snes.lorom) {
		if (off >= 0x8000u) {
			return 0;
		}
		if (bank <= 0x3Fu) {
			return off >= 0x6000u;
		}
		if (bank >= 0x70u && bank <= 0x7Du) {
			return 1;
		}
		if (bank >= 0xF0u) {
			return 1;
		}
		return 0;
	}
	if (off < 0x6000u || off >= 0x8000u) {
		return 0;
	}
	return (bank >= 0x20u && bank <= 0x3Fu) || (bank >= 0xA0u && bank <= 0xBFu);
}

static uint8_t* cpu_rom_bank_base(uint8_t bank) {
	uint32_t a;

	if (!g_snes.rom || !g_snes.rom_mask) {
		return NULL;
	}
	a = g_snes.lorom ? (((uint32_t)(bank & 0x7Fu)) << 15) : (((uint32_t)(bank & 0x3Fu)) << 16);
	a &= g_snes.rom_mask;
	return g_snes.rom + a;
}

static SNES_ALWAYSINLINE int bank_is_fast(uint8_t bank) {
	return g_snes.memsel && ((bank >= 0x40u && bank <= 0x7Du) || bank >= 0x80u);
}

void cpu65816_memsel_changed(void) {
	s_fast = bank_is_fast(g_snes.cpu.pbr);
}

static void cpu_set_pbr(uint8_t bank) {
	Cpu65816* c = &g_snes.cpu;

	c->pbr = bank;
	s_fast = bank_is_fast(bank);
	if (bank == 0x7Eu) {
		s_pbr_ptr = g_snes.wram;
		s_pbr_mask = 0xFFFFu;
		s_pbr_min = 0;
	} else if (bank == 0x7Fu) {
		s_pbr_ptr = g_snes.wram + 0x10000u;
		s_pbr_mask = 0xFFFFu;
		s_pbr_min = 0;
	} else {
		uint8_t* p = s_rom_bank[bank];

		s_pbr_ptr = p;
		s_pbr_mask = s_rom_index_mask;
		s_pbr_min = ((p != NULL) && ((bank & 0x40u) == 0u)) ? 0x8000u : 0u;
	}
}

static void cpu_page_map_build(void) {
	unsigned i;

	s_rom_index_mask = (g_snes.lorom ? 0x7FFFu : 0xFFFFu) & g_snes.rom_mask;
	for (i = 0; i < 256u; i++) {
		uint8_t bank = (uint8_t)i;
		uint8_t* p = NULL;

		if (bank != 0x7Eu && bank != 0x7Fu && g_snes.rom && g_snes.rom_mask) {
			if ((bank & 0x40u) == 0u) {
				/* system bank: upper half is cartridge ROM */
				p = cpu_rom_bank_base(bank);
			} else if (!cpu_sram_hit(bank, 0)) {
				/* full cartridge bank without SRAM in the lower half */
				p = cpu_rom_bank_base(bank);
			}
		}
		s_rom_bank[i] = p;
	}
}

static SNES_NOINLINE uint8_t cpu_rd8_slow(uint32_t a);
static SNES_NOINLINE void cpu_wr8_slow(uint32_t a, uint8_t v);

/* Side-effect-free code/data byte read used by the idle-loop detector. */
static SNES_NOINLINE uint8_t peek_code8(uint8_t bank, uint16_t off) {
	if (bank == 0x7Eu || bank == 0x7Fu) {
		return g_snes.wram[((bank & 1u) << 16) | off];
	}
	if (off >= 0x8000u || (bank & 0x40u)) {
		uint32_t a = g_snes.lorom ? (((bank & 0x7Fu) << 15) | (off & 0x7FFFu)) : (((bank & 0x3Fu) << 16) | off);
		uint32_t mask = g_snes.rom_mask;

		if (mask) {
			return g_snes.rom[a & mask];
		}
		if (a >= g_snes.rom_size) {
			a %= g_snes.rom_size;
		}
		return g_snes.rom[a];
	}
	if (off < 0x2000u && (bank < 0x40u || (bank >= 0x80u && bank < 0xC0u))) {
		return g_snes.wram[off];
	}
	return 0xFFu;
}

/* A taken branch at the end of a loop whose whole body is a single read of
 * WRAM or HVBJOY ($4212) can never change its condition within a CPU
 * segment: the read has no side effects and no event happens until the next
 * segment boundary.  The interpreter fast-forwards such wait loops (e.g.
 * LDA $10 / BEQ -4 waiting for the NMI flag) by consuming the rest of the
 * segment budget. */
static int is_idle_read(uint8_t bank, uint16_t pc, int len, const Cpu65816* c) {
	uint8_t op = peek_code8(bank, pc);
	uint16_t ea;

	(void)bank;
	if (len == 2) {
		if (op != 0xA5u) {
			return 0;
		}
		ea = (uint16_t)(c->dp + peek_code8(c->pbr, (uint16_t)(pc + 1u)));
		return ea < 0x2000u || ea == 0x4212u;
	}
	if (len == 3) {
		uint8_t db = c->db;

		if (op != 0xADu && op != 0x2Cu) {
			return 0;
		}
		ea = (uint16_t)(peek_code8(c->pbr, (uint16_t)(pc + 1u)) | ((uint16_t)peek_code8(c->pbr, (uint16_t)(pc + 2u)) << 8));
		if (ea == 0x4212u && (db < 0x40u || (db >= 0x80u && db < 0xC0u))) {
			return 1; /* HVBJOY */
		}
		if (db == 0x7Eu || db == 0x7Fu) {
			return 1; /* WRAM */
		}
		if (ea < 0x2000u && (db < 0x40u || (db >= 0x80u && db < 0xC0u))) {
			return 1; /* WRAM mirror */
		}
		return 0;
	}
	return 0;
}

/* Idle-loop detection is only meaningful when the branch target starts with
 * the narrow set of single-read opcodes it understands.  Checking the first
 * opcode through the cached program-bank pointer avoids calling into the
 * out-of-line peek/is_idle_read helpers for every taken branch. */
static SNES_ALWAYSINLINE int is_idle_read_fast(uint8_t bank, uint16_t pc, int len, const Cpu65816* c) {
	uint8_t* p = s_pbr_ptr;

	if (SNES_LIKELY((p != NULL) && (pc >= s_pbr_min))) {
		uint8_t op = p[pc & s_pbr_mask];

		if (op != 0xA5u && op != 0xADu && op != 0x2Cu) {
			return 0;
		}
		return is_idle_read(bank, pc, len, c);
	}
	return 0;
}

/* Slow path: SRAM, I/O ports, joypad, CPU/DMA registers and ROM reads.
 * The caller already handled the two hot WRAM regions (mirror and 7E/7F). */
static SNES_NOINLINE uint8_t cpu_rd8_slow(uint32_t a) {
	uint32_t bank = a >> 16;
	uint32_t off = a & 0xFFFFu;

	if (off >= 0x6000u && off < 0x8000u && g_snes.has_sram) {
		if (g_snes.lorom || (bank >= 0x20u && bank < 0x40u) || (bank >= 0xA0u && bank < 0xC0u)) {
			return g_snes.sram[off & (g_snes.sram_size - 1)];
		}
	}
	if (g_snes.has_sram && g_snes.lorom && off < 0x8000u && ((bank >= 0x70u && bank <= 0x7Du) || bank >= 0xF0u)) {
		return g_snes.sram[off & (g_snes.sram_size - 1)];
	}
	if (((bank & 0x40u) == 0u) ? (off >= 0x8000u) : (bank != 0x7Eu && bank != 0x7Fu)) {
		uint8_t* p = s_rom_bank[bank];

		if (SNES_LIKELY(p != NULL)) {
			return p[off & s_rom_index_mask];
		}
	}
	return snes_bus_read(a);
}

static SNES_NOINLINE void cpu_wr8_slow(uint32_t a, uint8_t v) {
	uint32_t bank = a >> 16;
	uint32_t off = a & 0xFFFFu;

	if (off >= 0x6000u && off < 0x8000u && g_snes.has_sram) {
		if (g_snes.lorom || (bank >= 0x20u && bank < 0x40u) || (bank >= 0xA0u && bank < 0xC0u)) {
			g_snes.sram[off & (g_snes.sram_size - 1)] = v;
			return;
		}
	}
	if (g_snes.has_sram && g_snes.lorom && off < 0x8000u && ((bank >= 0x70u && bank <= 0x7Du) || bank >= 0xF0u)) {
		g_snes.sram[off & (g_snes.sram_size - 1)] = v;
		return;
	}
	snes_bus_write(a, v);
}

static SNES_ALWAYSINLINE uint8_t cpu_rd8_core(uint32_t a) {
	uint32_t bank = a >> 16;
	uint32_t off = a & 0xFFFFu;

	if (off < 0x2000u && (bank & 0x40u) == 0u) {
		return g_snes.wram[off];
	}
	if (bank == 0x7Eu) {
		return g_snes.wram[off];
	}
	if (bank == 0x7Fu) {
		return g_snes.wram[0x10000u + off];
	}
	return cpu_rd8_slow(a);
}

static SNES_ALWAYSINLINE uint8_t cpu_rd8(uint32_t a) {
	return cpu_rd8_core(a);
}

static SNES_ALWAYSINLINE void cpu_wr8(uint32_t a, uint8_t v) {
	uint32_t bank = a >> 16;
	uint32_t off = a & 0xFFFFu;

	if (off < 0x2000u && (bank & 0x40u) == 0u) {
		g_snes.wram[off] = v;
		return;
	}
	if (bank == 0x7Eu) {
		g_snes.wram[off] = v;
		return;
	}
	if (bank == 0x7Fu) {
		g_snes.wram[0x10000u + off] = v;
		return;
	}
	cpu_wr8_slow(a, v);
}

static SNES_ALWAYSINLINE uint8_t rd8(uint32_t a) {
	return cpu_rd8(a);
}

static SNES_ALWAYSINLINE void wr8(uint32_t a, uint8_t v) {
	cpu_wr8(a, v);
}

/* Little-endian 16-bit access; the high byte wraps inside the bank. */
static SNES_ALWAYSINLINE uint16_t rd16(uint32_t a) {
	uint32_t bank = a & 0xFF0000u;
	uint16_t lo = rd8(a);
	uint16_t hi = rd8(bank | ((a + 1u) & 0xFFFFu));

	return (uint16_t)(lo | (hi << 8));
}

static SNES_ALWAYSINLINE void wr16(uint32_t a, uint16_t v) {
	uint32_t bank = a & 0xFF0000u;

	wr8(a, (uint8_t)v);
	wr8(bank | ((a + 1u) & 0xFFFFu), (uint8_t)(v >> 8));
}

/* 16-bit pointer fetch: page wrap (emulation, DL = 0) or bank wrap. */
static SNES_ALWAYSINLINE uint16_t rd16_ptr(uint32_t a, int page_wrap) {
	uint16_t lo = cpu_rd8_core(a);
	uint32_t hi_a;

	if (page_wrap) {
		hi_a = (a & 0xFF00u) | ((a + 1u) & 0xFFu);
	} else {
		hi_a = (a & 0xFF0000u) | ((a + 1u) & 0xFFFFu);
	}
	return (uint16_t)(lo | (cpu_rd8_core(hi_a) << 8));
}

/* 24-bit read (long indirect pointers); wraps inside the bank. */
static SNES_ALWAYSINLINE uint32_t rd24(uint32_t a) {
	uint32_t bank = a & 0xFF0000u;
	uint16_t off = (uint16_t)a;
	uint16_t lo = cpu_rd8_core(a);
	uint16_t mid = cpu_rd8_core(bank | ((off + 1u) & 0xFFFFu));

	return (uint32_t)lo | ((uint32_t)mid << 8) | ((uint32_t)cpu_rd8_core(bank | ((off + 2u) & 0xFFFFu)) << 16);
}

static SNES_ALWAYSINLINE uint8_t fetch8(void) {
	Cpu65816* c = &g_snes.cpu;
	uint16_t pc = c->pc++;
	uint8_t* p = s_pbr_ptr;

	if (SNES_LIKELY((p != NULL) && (pc >= s_pbr_min))) {
		return p[pc & s_pbr_mask];
	}
	return cpu_rd8_slow(((uint32_t)c->pbr << 16) | pc);
}

static SNES_NOINLINE uint16_t fetch16(void) {
	Cpu65816* c = &g_snes.cpu;
	uint16_t pc = c->pc;
	uint8_t* p = s_pbr_ptr;
	uint32_t mask = s_pbr_mask;

	if (SNES_LIKELY((p != NULL) && (pc >= s_pbr_min) && ((pc & mask) != mask))) {
		unsigned o = pc & mask;

		c->pc = (uint16_t)(pc + 2u);
		return (uint16_t)(p[o] | ((uint16_t)p[o + 1u] << 8));
	}
	c->pc = pc;
	{
		uint16_t lo = fetch8();
		uint16_t hi = fetch8();

		return (uint16_t)(lo | (hi << 8));
	}
}

static SNES_NOINLINE uint32_t fetch24(void) {
	uint16_t lo = fetch16();
	uint16_t hi = fetch8();

	return (uint32_t)lo | ((uint32_t)hi << 16);
}

/* Stack (always bank 0; emulation mode keeps S in page 1)                 */
/* ---------------------------------------------------------------------- */

static SNES_FORCEINLINE void push8(uint8_t v) {
	Cpu65816* c = &g_snes.cpu;

	if (s_emulation) {
		cpu_wr8(0x0100u | (c->s & 0xFFu), v);
		c->s = (uint16_t)(0x0100u | ((c->s - 1u) & 0xFFu));
	} else {
		cpu_wr8(c->s, v);
		c->s--;
	}
}

static SNES_FORCEINLINE uint8_t pull8(void) {
	Cpu65816* c = &g_snes.cpu;

	if (s_emulation) {
		c->s = (uint16_t)(0x0100u | ((c->s + 1u) & 0xFFu));
	} else {
		c->s++;
	}
	return cpu_rd8(c->s);
}

/* Pushes the high byte first (it lands at the higher address). */
static SNES_ALWAYSINLINE void push16(uint16_t v) {
	push8((uint8_t)(v >> 8));
	push8((uint8_t)v);
}

static SNES_ALWAYSINLINE uint16_t pull16(void) {
	uint16_t lo = pull8();
	uint16_t hi = pull8();

	return (uint16_t)(lo | (hi << 8));
}

/* Status byte pushed to the stack.  In emulation mode U always reads 1
 * and B is 1 for BRK/COP/PHP, 0 for IRQ/NMI; native mode pushes P as-is
 * (bit 4 is the X flag there). */
static void push_p(int soft) {
	uint8_t v = g_snes.cpu.p;

	if (s_emulation) {
		v |= 0x20u;
		if (soft) {
			v |= 0x10u;
		} else {
			v = (uint8_t)(v & ~0x10u);
		}
	}
	push8(v);
}

/* ---------------------------------------------------------------------- */
/* Effective address resolution                                            */
/* ---------------------------------------------------------------------- */

/* Resolves the operand address for the memory modes.  *pgx is set when the
 * low-byte index addition of a dp,X / (dp),X operand wraps a page (cycle
 * penalty, see the file header). */
static uint32_t ea(uint8_t mode, int* pgx) {
	Cpu65816* c = &g_snes.cpu;
	int page_wrap = s_emulation && (c->dp & 0xFFu) == 0;
	uint8_t off;
	uint16_t base;

	switch (mode) {
		case AM_DP:
			return (uint16_t)(c->dp + fetch8());
		case AM_DPX: {
			uint32_t x = c->x;
			off = fetch8();
			*pgx = ((uint32_t)(c->dp & 0xFFu) + off + x) > 0xFFu;
			if (page_wrap) {
				base = (uint16_t)(c->dp + off);
				return (uint16_t)((base & 0xFF00u) | ((base + (uint16_t)x) & 0xFFu));
			}
			return (uint16_t)(c->dp + off + x);
		}
		case AM_DPY: {
			uint32_t y = c->y;
			off = fetch8();
			if (page_wrap) {
				base = (uint16_t)(c->dp + off);
				return (uint16_t)((base & 0xFF00u) | ((base + (uint16_t)y) & 0xFFu));
			}
			return (uint16_t)(c->dp + off + y);
		}
		case AM_ABS:
			return ((uint32_t)c->db << 16) | fetch16();
		case AM_ABSX: {
			uint16_t a = fetch16();
			return ((uint32_t)c->db << 16) | (uint16_t)(a + c->x);
		}
		case AM_ABSY: {
			uint16_t a = fetch16();
			return ((uint32_t)c->db << 16) | (uint16_t)(a + c->y);
		}
		case AM_INDX: {
			uint32_t pa;
			uint16_t ptr;
			uint32_t x = c->x;
			off = fetch8();
			*pgx = ((uint32_t)(c->dp & 0xFFu) + off + x) > 0xFFu;
			if (page_wrap) {
				base = (uint16_t)(c->dp + off);
				pa = (base & 0xFF00u) | ((base + (uint16_t)x) & 0xFFu);
			} else {
				pa = (uint16_t)(c->dp + off + x);
			}
			ptr = rd16_ptr(pa, page_wrap);
			return ((uint32_t)c->db << 16) | ptr;
		}
		case AM_INDY: {
			uint16_t ptr = rd16_ptr((uint16_t)(c->dp + fetch8()), page_wrap);
			return ((uint32_t)c->db << 16) | (uint16_t)(ptr + c->y);
		}
		case AM_IND: {
			uint16_t ptr = rd16_ptr((uint16_t)(c->dp + fetch8()), page_wrap);
			return ((uint32_t)c->db << 16) | ptr;
		}
		case AM_LIND:
			return rd24((uint16_t)(c->dp + fetch8()));
		case AM_LINDY:
			return (rd24((uint16_t)(c->dp + fetch8())) + c->y) & 0xFFFFFFu;
		case AM_SR:
			return (uint16_t)(c->s + fetch8());
		case AM_SRY: {
			uint16_t ptr = rd16((uint16_t)(c->s + fetch8()));
			return ((((uint32_t)c->db << 16) | ptr) + c->y) & 0xFFFFFFu;
		}
		case AM_LONG:
			return fetch24();
		case AM_LONGX:
			return (fetch24() + c->x) & 0xFFFFFFu;
		default:
			return 0;
	}
}

/* Reads the instruction operand: from the program stream for immediates,
 * from memory otherwise. */
static SNES_ALWAYSINLINE uint16_t operand_read(uint8_t mode, uint32_t addr, int wide) {
	if (mode == AM_IMM_M || mode == AM_IMM_X) {
		return wide ? fetch16() : fetch8();
	}
	if (wide) {
		uint32_t bank = addr & 0xFF0000u;
		uint16_t lo = cpu_rd8_core(addr);
		uint16_t hi = cpu_rd8_core(bank | ((addr + 1u) & 0xFFFFu));

		return (uint16_t)(lo | (hi << 8));
	}
	return cpu_rd8_core(addr);
}

/* ---------------------------------------------------------------------- */
/* ALU                                                                     */
/* ---------------------------------------------------------------------- */

static void do_adc(uint16_t v, int wide) {
	Cpu65816* c = &g_snes.cpu;
	int carry = (c->p & F65816_C) != 0;

	if (c->p & F65816_D) {
		if (wide) {
			uint32_t result;
			uint32_t cy = (uint32_t)carry;
			uint8_t p;

			result = (c->a & 0x000Fu) + (v & 0x000Fu) + cy;
			if (result > 0x0009u) {
				result += 0x0006u;
			}
			cy = (result > 0x000Fu);
			result = (c->a & 0x00F0u) + (v & 0x00F0u) + (result & 0x000Fu) + cy * 0x10u;
			if (result > 0x009Fu) {
				result += 0x0060u;
			}
			cy = (result > 0x00FFu);
			result = (c->a & 0x0F00u) + (v & 0x0F00u) + (result & 0x00FFu) + cy * 0x100u;
			if (result > 0x09FFu) {
				result += 0x0600u;
			}
			cy = (result > 0x0FFFu);
			result = (c->a & 0xF000u) + (v & 0xF000u) + (result & 0x0FFFu) + cy * 0x1000u;

			p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));
			if ((c->a & 0x8000u) == (v & 0x8000u) && (c->a & 0x8000u) != (result & 0x8000u)) {
				p |= F65816_V;
			}
			if (result > 0x9FFFu) {
				result += 0x6000u;
			}
			if (result > 0xFFFFu) {
				p |= F65816_C;
			}
			c->a = (uint16_t)result;
			if (c->a & 0x8000u) {
				p |= F65816_N;
			}
			if (c->a == 0) {
				p |= F65816_Z;
			}
			c->p = p;
		} else {
			uint32_t result;
			uint32_t cy = (uint32_t)carry;
			uint8_t p;
			uint8_t al = (uint8_t)c->a;

			result = (al & 0x0Fu) + (v & 0x0Fu) + cy;
			if (result > 0x09u) {
				result += 0x06u;
			}
			cy = (result > 0x0Fu);
			result = (al & 0xF0u) + (v & 0xF0u) + (result & 0x0Fu) + cy * 0x10u;

			p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));
			if ((al & 0x80u) == ((uint8_t)v & 0x80u) && (al & 0x80u) != (result & 0x80u)) {
				p |= F65816_V;
			}
			if (result > 0x9Fu) {
				result += 0x60u;
			}
			if (result > 0xFFu) {
				p |= F65816_C;
			}
			c->a = (uint16_t)((c->a & 0xFF00u) | (result & 0xFFu));
			if (result & 0x80u) {
				p |= F65816_N;
			}
			if ((result & 0xFFu) == 0) {
				p |= F65816_Z;
			}
			c->p = p;
		}
	} else if (wide) {
		uint32_t r = (uint32_t)c->a + v + (uint32_t)carry;
		uint8_t p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));

		if (r > 0xFFFFu) {
			p |= F65816_C;
		}
		if (~(c->a ^ v) & (v ^ (uint16_t)r) & 0x8000u) {
			p |= F65816_V;
		}
		c->a = (uint16_t)r;
		if (c->a & 0x8000u) {
			p |= F65816_N;
		}
		if (c->a == 0) {
			p |= F65816_Z;
		}
		c->p = p;
	} else {
		uint16_t r = (uint16_t)((c->a & 0xFFu) + (v & 0xFFu) + (uint32_t)carry);
		uint8_t p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));

		if (r > 0xFFu) {
			p |= F65816_C;
		}
		if (~(c->a ^ v) & (v ^ r) & 0x80u) {
			p |= F65816_V;
		}
		c->a = (uint16_t)((c->a & 0xFF00u) | (r & 0xFFu));
		if (r & 0x80u) {
			p |= F65816_N;
		}
		if ((r & 0xFFu) == 0) {
			p |= F65816_Z;
		}
		c->p = p;
	}
}

static void do_sbc(uint16_t v, int wide) {
	Cpu65816* c = &g_snes.cpu;
	int carry = (c->p & F65816_C) != 0;

	if (c->p & F65816_D) {
		if (wide) {
			int32_t result;
			int cy = carry;
			uint8_t p;
			uint16_t inv = (uint16_t)~v;

			result = (c->a & 0x000Fu) + (inv & 0x000Fu) + cy;
			if (result < 0x0010) {
				result -= 0x0006;
			}
			cy = (result > 0x000F);
			result = (c->a & 0x00F0u) + (inv & 0x00F0u) + (result & 0x000Fu) + cy * 0x10;
			if (result < 0x0100) {
				result -= 0x0060;
			}
			cy = (result > 0x00FF);
			result = (c->a & 0x0F00u) + (inv & 0x0F00u) + (result & 0x00FFu) + cy * 0x100;
			if (result < 0x1000) {
				result -= 0x0600;
			}
			cy = (result > 0x0FFF);
			result = (c->a & 0xF000u) + (inv & 0xF000u) + (result & 0x0FFFu) + cy * 0x1000;

			p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));
			if ((c->a ^ v) & (c->a ^ (uint16_t)result) & 0x8000u) {
				p |= F65816_V;
			}
			if (result < 0x10000) {
				result -= 0x6000;
			}
			if (result > 0xFFFF) {
				p |= F65816_C;
			}
			c->a = (uint16_t)((uint32_t)result & 0xFFFFu);
			if (c->a & 0x8000u) {
				p |= F65816_N;
			}
			if (c->a == 0) {
				p |= F65816_Z;
			}
			c->p = p;
		} else {
			int32_t result;
			int cy = carry;
			uint8_t p;
			uint8_t al = (uint8_t)c->a;
			uint8_t inv = (uint8_t)~v;

			result = (al & 0x0Fu) + (inv & 0x0Fu) + cy;
			if (result < 0x10) {
				result -= 0x06;
			}
			cy = (result > 0x0F);
			result = (al & 0xF0u) + (inv & 0xF0u) + (result & 0x0Fu) + cy * 0x10;

			p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));
			if ((al ^ (uint8_t)v) & (al ^ (uint8_t)result) & 0x80u) {
				p |= F65816_V;
			}
			if (result < 0x100) {
				result -= 0x60;
			}
			if (result > 0xFF) {
				p |= F65816_C;
			}
			c->a = (uint16_t)((c->a & 0xFF00u) | ((uint32_t)result & 0xFFu));
			if (result & 0x80) {
				p |= F65816_N;
			}
			if ((result & 0xFF) == 0) {
				p |= F65816_Z;
			}
			c->p = p;
		}
	} else if (wide) {
		int32_t r = (int32_t)c->a - (int32_t)v + carry - 1;
		uint8_t p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));

		if (r >= 0) {
			p |= F65816_C;
		}
		if ((c->a ^ v) & (c->a ^ (uint16_t)r) & 0x8000u) {
			p |= F65816_V;
		}
		c->a = (uint16_t)r;
		if (c->a & 0x8000u) {
			p |= F65816_N;
		}
		if (c->a == 0) {
			p |= F65816_Z;
		}
		c->p = p;
	} else {
		int32_t r = (int32_t)(c->a & 0xFFu) - (int32_t)(v & 0xFFu) + carry - 1;
		uint8_t p = (uint8_t)(c->p & ~(F65816_V | F65816_C | F65816_Z | F65816_N));

		if (r >= 0) {
			p |= F65816_C;
		}
		if ((c->a ^ v) & (c->a ^ (uint16_t)r) & 0x80u) {
			p |= F65816_V;
		}
		c->a = (uint16_t)((c->a & 0xFF00u) | ((uint32_t)r & 0xFFu));
		if (r & 0x80) {
			p |= F65816_N;
		}
		if ((r & 0xFF) == 0) {
			p |= F65816_Z;
		}
		c->p = p;
	}
}

/* CMP / CPX / CPY: C = reg >= v, Z = reg == v, N = sign of the result. */
static void do_cmp(uint16_t r, uint16_t v, int wide) {
	uint8_t p = (uint8_t)(g_snes.cpu.p & ~(F65816_C | F65816_Z | F65816_N));

	if (wide) {
		uint16_t d = (uint16_t)(r - v);

		p |= (uint8_t)(r < v ? 0u : F65816_C);
		p |= (uint8_t)((uint8_t)(d == 0) << 1);
		p |= (uint8_t)((d >> 8) & F65816_N);
	} else {
		uint8_t rl = (uint8_t)r;
		uint8_t vl = (uint8_t)v;
		uint8_t d = (uint8_t)(rl - vl);

		p |= (uint8_t)(rl < vl ? 0u : F65816_C);
		p |= (uint8_t)((uint8_t)(d == 0) << 1);
		p |= (uint8_t)(d & F65816_N);
	}
	g_snes.cpu.p = p;
}

/* ASL / LSR / ROL / ROR (op = kind - K_ASL).  Sets C, Z and N. */
static uint16_t do_shift(int op, uint16_t v, int wide) {
	int carry_in = (g_snes.cpu.p & F65816_C) != 0;
	uint8_t p = (uint8_t)(g_snes.cpu.p & ~(F65816_C | F65816_Z | F65816_N));
	uint16_t r;

	if (wide) {
		switch (op) {
			case 0: /* ASL */
				if (v & 0x8000u) {
					p |= F65816_C;
				}
				r = (uint16_t)(v << 1);
				break;
			case 1: /* LSR */
				if (v & 1u) {
					p |= F65816_C;
				}
				r = (uint16_t)(v >> 1);
				break;
			case 2: /* ROL */
				if (v & 0x8000u) {
					p |= F65816_C;
				}
				r = (uint16_t)((v << 1) | (carry_in ? 1u : 0u));
				break;
			default: /* ROR */
				if (v & 1u) {
					p |= F65816_C;
				}
				r = (uint16_t)((v >> 1) | (carry_in ? 0x8000u : 0u));
				break;
		}
		if (r & 0x8000u) {
			p |= F65816_N;
		}
		if (r == 0) {
			p |= F65816_Z;
		}
	} else {
		uint8_t b = (uint8_t)v;

		switch (op) {
			case 0: /* ASL */
				if (b & 0x80u) {
					p |= F65816_C;
				}
				r = (uint16_t)((b << 1) & 0xFFu);
				break;
			case 1: /* LSR */
				if (b & 1u) {
					p |= F65816_C;
				}
				r = (uint16_t)(b >> 1);
				break;
			case 2: /* ROL */
				if (b & 0x80u) {
					p |= F65816_C;
				}
				r = (uint16_t)(((b << 1) | (carry_in ? 1u : 0u)) & 0xFFu);
				break;
			default: /* ROR */
				if (b & 1u) {
					p |= F65816_C;
				}
				r = (uint16_t)(((b >> 1) | (carry_in ? 0x80u : 0u)) & 0xFFu);
				break;
		}
		if (r & 0x80u) {
			p |= F65816_N;
		}
		if (r == 0) {
			p |= F65816_Z;
		}
	}
	g_snes.cpu.p = p;
	return r;
}

/* INC / DEC at the given width; sets Z and N. */
static uint16_t do_incdec(int dec, uint16_t v, int wide) {
	uint16_t mask = wide ? 0xFFFFu : 0xFFu;
	uint16_t r;

	v &= mask;
	if (dec) {
		r = (uint16_t)((v - 1u) & mask);
	} else {
		r = (uint16_t)((v + 1u) & mask);
	}
	if (wide) {
		set_nz16(r);
	} else {
		set_nz8((uint8_t)r);
	}
	return r;
}

/* ---------------------------------------------------------------------- */
/* Exceptions                                                              */
/* ---------------------------------------------------------------------- */

/* Pushes the state and jumps through the vector.  `soft` marks BRK/COP
 * (B set in the pushed status).  Cycles are charged by the caller. */
static void enter_exception(uint16_t vec_native, uint16_t vec_emu, int soft) {
	Cpu65816* c = &g_snes.cpu;

	if (!s_emulation) {
		push8(c->pbr);
	}
	push16(c->pc);
	push_p(soft);
	c->p = (uint8_t)((c->p | F65816_I) & ~F65816_D);
	c->pc = rd16(s_emulation ? vec_emu : vec_native);
	cpu_set_pbr(0);
}

/* ---------------------------------------------------------------------- */
/* Opcode table (all 256 opcodes)                                          */
/* ---------------------------------------------------------------------- */

static const Op s_ops[256] = {
	/* 00 */ { AM_IMP, K_BRK, 7, 0 }, /* BRK                    */
	/* 01 */ { AM_INDX, K_ORA, 6, CY_M16 | CY_DPR | CY_PG },
	/* 02 */ { AM_IMP, K_BRK, 7, 1 }, /* COP                    */
	/* 03 */ { AM_SR, K_ORA, 4, CY_M16 },
	/* 04 */ { AM_DP, K_TSB, 5, CY_M2 | CY_DPR },
	/* 05 */ { AM_DP, K_ORA, 3, CY_M16 | CY_DPR },
	/* 06 */ { AM_DP, K_ASL, 5, CY_M2 | CY_DPR },
	/* 07 */ { AM_LIND, K_ORA, 6, CY_M16 | CY_DPR },
	/* 08 */ { AM_IMP, K_PUSH, 3, 1 }, /* PHP                    */
	/* 09 */ { AM_IMM_M, K_ORA, 2, CY_M16 },
	/* 0A */ { AM_IMP, K_ASL, 2, 0 }, /* ASL A                  */
	/* 0B */ { AM_IMP, K_PUSH, 4, 6 }, /* PHD                    */
	/* 0C */ { AM_ABS, K_TSB, 6, CY_M2 },
	/* 0D */ { AM_ABS, K_ORA, 4, CY_M16 },
	/* 0E */ { AM_ABS, K_ASL, 6, CY_M2 },
	/* 0F */ { AM_LONG, K_ORA, 5, CY_M16 },

	/* 10 */ { AM_REL, K_COND, 2, COND_BPL }, /* BPL                    */
	/* 11 */ { AM_INDY, K_ORA, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* 12 */ { AM_IND, K_ORA, 5, CY_M16 | CY_DPR },
	/* 13 */ { AM_SRY, K_ORA, 7, CY_M16 },
	/* 14 */ { AM_DP, K_TRB, 5, CY_M2 | CY_DPR },
	/* 15 */ { AM_DPX, K_ORA, 4, CY_M16 | CY_DPR | CY_PG },
	/* 16 */ { AM_DPX, K_ASL, 6, CY_M2 | CY_DPR | CY_PG },
	/* 17 */ { AM_LINDY, K_ORA, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* 18 */ { AM_IMP, K_FLAG, 2, 0x01 }, /* CLC                    */
	/* 19 */ { AM_ABSY, K_ORA, 4, CY_M16 | CY_SLOW },
	/* 1A */ { AM_IMP, K_INC, 2, 0 }, /* INA                    */
	/* 1B */ { AM_IMP, K_XFER, 2, 11 }, /* TCS                    */
	/* 1C */ { AM_ABS, K_TRB, 6, CY_M2 },
	/* 1D */ { AM_ABSX, K_ORA, 4, CY_M16 | CY_SLOW },
	/* 1E */ { AM_ABSX, K_ASL, 7, CY_M2 },
	/* 1F */ { AM_LONGX, K_ORA, 5, CY_M16 | CY_SLOW },

	/* 20 */ { AM_IMP, K_JSR, 6, 0 }, /* JSR                    */
	/* 21 */ { AM_INDX, K_AND, 6, CY_M16 | CY_DPR | CY_PG },
	/* 22 */ { AM_IMP, K_JSL, 8, 0 }, /* JSL                    */
	/* 23 */ { AM_SR, K_AND, 4, CY_M16 },
	/* 24 */ { AM_DP, K_BIT, 3, CY_M16 | CY_DPR },
	/* 25 */ { AM_DP, K_AND, 3, CY_M16 | CY_DPR },
	/* 26 */ { AM_DP, K_ROL, 5, CY_M2 | CY_DPR },
	/* 27 */ { AM_LIND, K_AND, 6, CY_M16 | CY_DPR },
	/* 28 */ { AM_IMP, K_PULL, 4, 1 }, /* PLP                    */
	/* 29 */ { AM_IMM_M, K_AND, 2, CY_M16 },
	/* 2A */ { AM_IMP, K_ROL, 2, 0 }, /* ROL A                  */
	/* 2B */ { AM_IMP, K_PULL, 5, 5 }, /* PLD                    */
	/* 2C */ { AM_ABS, K_BIT, 4, CY_M16 },
	/* 2D */ { AM_ABS, K_AND, 4, CY_M16 },
	/* 2E */ { AM_ABS, K_ROL, 6, CY_M2 },
	/* 2F */ { AM_LONG, K_AND, 5, CY_M16 },

	/* 30 */ { AM_REL, K_COND, 2, COND_BMI }, /* BMI                    */
	/* 31 */ { AM_INDY, K_AND, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* 32 */ { AM_IND, K_AND, 5, CY_M16 | CY_DPR },
	/* 33 */ { AM_SRY, K_AND, 7, CY_M16 },
	/* 34 */ { AM_DPX, K_BIT, 4, CY_M16 | CY_DPR | CY_PG },
	/* 35 */ { AM_DPX, K_AND, 4, CY_M16 | CY_DPR | CY_PG },
	/* 36 */ { AM_DPX, K_ROL, 6, CY_M2 | CY_DPR | CY_PG },
	/* 37 */ { AM_LINDY, K_AND, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* 38 */ { AM_IMP, K_FLAG, 2, 0x81 }, /* SEC                    */
	/* 39 */ { AM_ABSY, K_AND, 4, CY_M16 | CY_SLOW },
	/* 3A */ { AM_IMP, K_DEC, 2, 0 }, /* DEA                    */
	/* 3B */ { AM_IMP, K_XFER, 2, 10 }, /* TSC                    */
	/* 3C */ { AM_ABSX, K_BIT, 4, CY_M16 | CY_SLOW },
	/* 3D */ { AM_ABSX, K_AND, 4, CY_M16 | CY_SLOW },
	/* 3E */ { AM_ABSX, K_ROL, 7, CY_M2 },
	/* 3F */ { AM_LONGX, K_AND, 5, CY_M16 | CY_SLOW },

	/* 40 */ { AM_IMP, K_RTI, 6, 0 }, /* RTI                    */
	/* 41 */ { AM_INDX, K_EOR, 6, CY_M16 | CY_DPR | CY_PG },
	/* 42 */ { AM_IMP, K_WDM, 2, 0 }, /* WDM                    */
	/* 43 */ { AM_SR, K_EOR, 4, CY_M16 },
	/* 44 */ { AM_IMP, K_MVN, 7, 0 }, /* MVP                    */
	/* 45 */ { AM_DP, K_EOR, 3, CY_M16 | CY_DPR },
	/* 46 */ { AM_DP, K_LSR, 5, CY_M2 | CY_DPR },
	/* 47 */ { AM_LIND, K_EOR, 6, CY_M16 | CY_DPR },
	/* 48 */ { AM_IMP, K_PUSH, 3, 0 }, /* PHA                    */
	/* 49 */ { AM_IMM_M, K_EOR, 2, CY_M16 },
	/* 4A */ { AM_IMP, K_LSR, 2, 0 }, /* LSR A                  */
	/* 4B */ { AM_IMP, K_PUSH, 3, 5 }, /* PHK                    */
	/* 4C */ { AM_IMP, K_JMP, 3, 0 }, /* JMP                    */
	/* 4D */ { AM_ABS, K_EOR, 4, CY_M16 },
	/* 4E */ { AM_ABS, K_LSR, 6, CY_M2 },
	/* 4F */ { AM_LONG, K_EOR, 5, CY_M16 },

	/* 50 */ { AM_REL, K_COND, 2, COND_BVC }, /* BVC                    */
	/* 51 */ { AM_INDY, K_EOR, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* 52 */ { AM_IND, K_EOR, 5, CY_M16 | CY_DPR },
	/* 53 */ { AM_SRY, K_EOR, 7, CY_M16 },
	/* 54 */ { AM_IMP, K_MVN, 7, 1 }, /* MVN                    */
	/* 55 */ { AM_DPX, K_EOR, 4, CY_M16 | CY_DPR | CY_PG },
	/* 56 */ { AM_DPX, K_LSR, 6, CY_M2 | CY_DPR | CY_PG },
	/* 57 */ { AM_LINDY, K_EOR, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* 58 */ { AM_IMP, K_FLAG, 2, 0x04 }, /* CLI                    */
	/* 59 */ { AM_ABSY, K_EOR, 4, CY_M16 | CY_SLOW },
	/* 5A */ { AM_IMP, K_PUSH, 3, 3 }, /* PHY                    */
	/* 5B */ { AM_IMP, K_XFER, 2, 9 }, /* TCD                    */
	/* 5C */ { AM_IMP, K_JML, 4, 0 }, /* JML                    */
	/* 5D */ { AM_ABSX, K_EOR, 4, CY_M16 | CY_SLOW },
	/* 5E */ { AM_ABSX, K_LSR, 7, CY_M2 },
	/* 5F */ { AM_LONGX, K_EOR, 5, CY_M16 | CY_SLOW },

	/* 60 */ { AM_IMP, K_RTS, 6, 0 }, /* RTS                    */
	/* 61 */ { AM_INDX, K_ADC, 6, CY_M16 | CY_DPR | CY_PG },
	/* 62 */ { AM_IMP, K_PER, 6, 0 }, /* PER                    */
	/* 63 */ { AM_SR, K_ADC, 4, CY_M16 },
	/* 64 */ { AM_DP, K_STZ, 3, CY_M16 | CY_DPR },
	/* 65 */ { AM_DP, K_ADC, 3, CY_M16 | CY_DPR },
	/* 66 */ { AM_DP, K_ROR, 5, CY_M2 | CY_DPR },
	/* 67 */ { AM_LIND, K_ADC, 6, CY_M16 | CY_DPR },
	/* 68 */ { AM_IMP, K_PULL, 4, 0 }, /* PLA                    */
	/* 69 */ { AM_IMM_M, K_ADC, 2, CY_M16 },
	/* 6A */ { AM_IMP, K_ROR, 2, 0 }, /* ROR A                  */
	/* 6B */ { AM_IMP, K_RTL, 6, 0 }, /* RTL                    */
	/* 6C */ { AM_IMP, K_JMPI, 5, 0 }, /* JMP (abs)              */
	/* 6D */ { AM_ABS, K_ADC, 4, CY_M16 },
	/* 6E */ { AM_ABS, K_ROR, 6, CY_M2 },
	/* 6F */ { AM_LONG, K_ADC, 5, CY_M16 },

	/* 70 */ { AM_REL, K_COND, 2, COND_BVS }, /* BVS                    */
	/* 71 */ { AM_INDY, K_ADC, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* 72 */ { AM_IND, K_ADC, 5, CY_M16 | CY_DPR },
	/* 73 */ { AM_SRY, K_ADC, 7, CY_M16 },
	/* 74 */ { AM_DPX, K_STZ, 4, CY_M16 | CY_DPR | CY_PG },
	/* 75 */ { AM_DPX, K_ADC, 4, CY_M16 | CY_DPR | CY_PG },
	/* 76 */ { AM_DPX, K_ROR, 6, CY_M2 | CY_DPR | CY_PG },
	/* 77 */ { AM_LINDY, K_ADC, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* 78 */ { AM_IMP, K_FLAG, 2, 0x84 }, /* SEI                    */
	/* 79 */ { AM_ABSY, K_ADC, 4, CY_M16 | CY_SLOW },
	/* 7A */ { AM_IMP, K_PULL, 4, 3 }, /* PLY                    */
	/* 7B */ { AM_IMP, K_XFER, 2, 8 }, /* TDC                    */
	/* 7C */ { AM_IMP, K_JMPX, 6, 0 }, /* JMP (abs,X)            */
	/* 7D */ { AM_ABSX, K_ADC, 4, CY_M16 | CY_SLOW },
	/* 7E */ { AM_ABSX, K_ROR, 7, CY_M2 },
	/* 7F */ { AM_LONGX, K_ADC, 5, CY_M16 | CY_SLOW },

	/* 80 */ { AM_REL, K_BRA, 2, 0 }, /* BRA                    */
	/* 81 */ { AM_INDX, K_STA, 6, CY_M16 | CY_DPR | CY_PG },
	/* 82 */ { AM_RELL, K_BRL, 4, 0 }, /* BRL                    */
	/* 83 */ { AM_SR, K_STA, 4, CY_M16 },
	/* 84 */ { AM_DP, K_STY, 3, CY_X16 | CY_DPR },
	/* 85 */ { AM_DP, K_STA, 3, CY_M16 | CY_DPR },
	/* 86 */ { AM_DP, K_STX, 3, CY_X16 | CY_DPR },
	/* 87 */ { AM_LIND, K_STA, 6, CY_M16 | CY_DPR },
	/* 88 */ { AM_IMP, K_DEC, 2, 2 }, /* DEY                    */
	/* 89 */ { AM_IMM_M, K_BIT, 2, CY_M16 },
	/* 8A */ { AM_IMP, K_XFER, 2, 4 }, /* TXA                    */
	/* 8B */ { AM_IMP, K_PUSH, 3, 4 }, /* PHB                    */
	/* 8C */ { AM_ABS, K_STY, 4, CY_X16 },
	/* 8D */ { AM_ABS, K_STA, 4, CY_M16 },
	/* 8E */ { AM_ABS, K_STX, 4, CY_X16 },
	/* 8F */ { AM_LONG, K_STA, 5, CY_M16 },

	/* 90 */ { AM_REL, K_COND, 2, COND_BCC }, /* BCC                    */
	/* 91 */ { AM_INDY, K_STA, 6, CY_M16 | CY_DPR },
	/* 92 */ { AM_IND, K_STA, 5, CY_M16 | CY_DPR },
	/* 93 */ { AM_SRY, K_STA, 7, CY_M16 },
	/* 94 */ { AM_DPX, K_STY, 4, CY_X16 | CY_DPR | CY_PG },
	/* 95 */ { AM_DPX, K_STA, 4, CY_M16 | CY_DPR | CY_PG },
	/* 96 */ { AM_DPY, K_STX, 4, CY_X16 | CY_DPR },
	/* 97 */ { AM_LINDY, K_STA, 6, CY_M16 | CY_DPR },
	/* 98 */ { AM_IMP, K_XFER, 2, 3 }, /* TYA                    */
	/* 99 */ { AM_ABSY, K_STA, 5, CY_M16 },
	/* 9A */ { AM_IMP, K_XFER, 2, 5 }, /* TXS                    */
	/* 9B */ { AM_IMP, K_XFER, 2, 6 }, /* TXY                    */
	/* 9C */ { AM_ABS, K_STZ, 4, CY_M16 },
	/* 9D */ { AM_ABSX, K_STA, 5, CY_M16 },
	/* 9E */ { AM_ABSX, K_STZ, 5, CY_M16 },
	/* 9F */ { AM_LONGX, K_STA, 5, CY_M16 },

	/* A0 */ { AM_IMM_X, K_LDY, 2, CY_X16 }, /* LDY #                  */
	/* A1 */ { AM_INDX, K_LDA, 6, CY_M16 | CY_DPR | CY_PG },
	/* A2 */ { AM_IMM_X, K_LDX, 2, CY_X16 }, /* LDX #                  */
	/* A3 */ { AM_SR, K_LDA, 4, CY_M16 },
	/* A4 */ { AM_DP, K_LDY, 3, CY_X16 | CY_DPR },
	/* A5 */ { AM_DP, K_LDA, 3, CY_M16 | CY_DPR },
	/* A6 */ { AM_DP, K_LDX, 3, CY_X16 | CY_DPR },
	/* A7 */ { AM_LIND, K_LDA, 6, CY_M16 | CY_DPR },
	/* A8 */ { AM_IMP, K_XFER, 2, 0 }, /* TAY                    */
	/* A9 */ { AM_IMM_M, K_LDA, 2, CY_M16 },
	/* AA */ { AM_IMP, K_XFER, 2, 1 }, /* TAX                    */
	/* AB */ { AM_IMP, K_PULL, 4, 4 }, /* PLB                    */
	/* AC */ { AM_ABS, K_LDY, 4, CY_X16 },
	/* AD */ { AM_ABS, K_LDA, 4, CY_M16 },
	/* AE */ { AM_ABS, K_LDX, 4, CY_X16 },
	/* AF */ { AM_LONG, K_LDA, 5, CY_M16 },

	/* B0 */ { AM_REL, K_COND, 2, COND_BCS }, /* BCS                    */
	/* B1 */ { AM_INDY, K_LDA, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* B2 */ { AM_IND, K_LDA, 5, CY_M16 | CY_DPR },
	/* B3 */ { AM_SRY, K_LDA, 7, CY_M16 },
	/* B4 */ { AM_DPX, K_LDY, 4, CY_X16 | CY_DPR | CY_PG },
	/* B5 */ { AM_DPX, K_LDA, 4, CY_M16 | CY_DPR | CY_PG },
	/* B6 */ { AM_DPY, K_LDX, 4, CY_X16 | CY_DPR },
	/* B7 */ { AM_LINDY, K_LDA, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* B8 */ { AM_IMP, K_FLAG, 2, 0x40 }, /* CLV                    */
	/* B9 */ { AM_ABSY, K_LDA, 4, CY_M16 | CY_SLOW },
	/* BA */ { AM_IMP, K_XFER, 2, 2 }, /* TSX                    */
	/* BB */ { AM_IMP, K_XFER, 2, 7 }, /* TYX                    */
	/* BC */ { AM_ABSX, K_LDY, 4, CY_X16 | CY_SLOW },
	/* BD */ { AM_ABSX, K_LDA, 4, CY_M16 | CY_SLOW },
	/* BE */ { AM_ABSY, K_LDX, 4, CY_X16 | CY_SLOW },
	/* BF */ { AM_LONGX, K_LDA, 5, CY_M16 | CY_SLOW },

	/* C0 */ { AM_IMM_X, K_CPY, 2, CY_X16 }, /* CPY #                  */
	/* C1 */ { AM_INDX, K_CMP, 6, CY_M16 | CY_DPR | CY_PG },
	/* C2 */ { AM_IMP, K_REP, 3, 0 }, /* REP                    */
	/* C3 */ { AM_SR, K_CMP, 4, CY_M16 },
	/* C4 */ { AM_DP, K_CPY, 3, CY_X16 | CY_DPR },
	/* C5 */ { AM_DP, K_CMP, 3, CY_M16 | CY_DPR },
	/* C6 */ { AM_DP, K_DEC, 5, CY_M2 | CY_DPR },
	/* C7 */ { AM_LIND, K_CMP, 6, CY_M16 | CY_DPR },
	/* C8 */ { AM_IMP, K_INC, 2, 2 }, /* INY                    */
	/* C9 */ { AM_IMM_M, K_CMP, 2, CY_M16 },
	/* CA */ { AM_IMP, K_DEC, 2, 1 }, /* DEX                    */
	/* CB */ { AM_IMP, K_WAI, 3, 0 }, /* WAI                    */
	/* CC */ { AM_ABS, K_CPY, 4, CY_X16 },
	/* CD */ { AM_ABS, K_CMP, 4, CY_M16 },
	/* CE */ { AM_ABS, K_DEC, 6, CY_M2 },
	/* CF */ { AM_LONG, K_CMP, 5, CY_M16 },

	/* D0 */ { AM_REL, K_COND, 2, COND_BNE }, /* BNE                    */
	/* D1 */ { AM_INDY, K_CMP, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* D2 */ { AM_IND, K_CMP, 5, CY_M16 | CY_DPR },
	/* D3 */ { AM_SRY, K_CMP, 7, CY_M16 },
	/* D4 */ { AM_IMP, K_PEI, 6, CY_DPR }, /* PEI                    */
	/* D5 */ { AM_DPX, K_CMP, 4, CY_M16 | CY_DPR | CY_PG },
	/* D6 */ { AM_DPX, K_DEC, 6, CY_M2 | CY_DPR | CY_PG },
	/* D7 */ { AM_LINDY, K_CMP, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* D8 */ { AM_IMP, K_FLAG, 2, 0x08 }, /* CLD                    */
	/* D9 */ { AM_ABSY, K_CMP, 4, CY_M16 | CY_SLOW },
	/* DA */ { AM_IMP, K_PUSH, 3, 2 }, /* PHX                    */
	/* DB */ { AM_IMP, K_STP, 3, 0 }, /* STP                    */
	/* DC */ { AM_IMP, K_JMPL, 6, 0 }, /* JML [abs]              */
	/* DD */ { AM_ABSX, K_CMP, 4, CY_M16 | CY_SLOW },
	/* DE */ { AM_ABSX, K_DEC, 7, CY_M2 },
	/* DF */ { AM_LONGX, K_CMP, 5, CY_M16 | CY_SLOW },

	/* E0 */ { AM_IMM_X, K_CPX, 2, CY_X16 }, /* CPX #                  */
	/* E1 */ { AM_INDX, K_SBC, 6, CY_M16 | CY_DPR | CY_PG },
	/* E2 */ { AM_IMP, K_REP, 3, 1 }, /* SEP                    */
	/* E3 */ { AM_SR, K_SBC, 4, CY_M16 },
	/* E4 */ { AM_DP, K_CPX, 3, CY_X16 | CY_DPR },
	/* E5 */ { AM_DP, K_SBC, 3, CY_M16 | CY_DPR },
	/* E6 */ { AM_DP, K_INC, 5, CY_M2 | CY_DPR },
	/* E7 */ { AM_LIND, K_SBC, 6, CY_M16 | CY_DPR },
	/* E8 */ { AM_IMP, K_INC, 2, 1 }, /* INX                    */
	/* E9 */ { AM_IMM_M, K_SBC, 2, CY_M16 },
	/* EA */ { AM_IMP, K_NOP, 2, 0 }, /* NOP                    */
	/* EB */ { AM_IMP, K_XBA, 3, 0 }, /* XBA                    */
	/* EC */ { AM_ABS, K_CPX, 4, CY_X16 },
	/* ED */ { AM_ABS, K_SBC, 4, CY_M16 },
	/* EE */ { AM_ABS, K_INC, 6, CY_M2 },
	/* EF */ { AM_LONG, K_SBC, 5, CY_M16 },

	/* F0 */ { AM_REL, K_COND, 2, COND_BEQ }, /* BEQ                    */
	/* F1 */ { AM_INDY, K_SBC, 5, CY_M16 | CY_DPR | CY_SLOW },
	/* F2 */ { AM_IND, K_SBC, 5, CY_M16 | CY_DPR },
	/* F3 */ { AM_SRY, K_SBC, 7, CY_M16 },
	/* F4 */ { AM_IMP, K_PEA, 5, 0 }, /* PEA                    */
	/* F5 */ { AM_DPX, K_SBC, 4, CY_M16 | CY_DPR | CY_PG },
	/* F6 */ { AM_DPX, K_INC, 6, CY_M2 | CY_DPR | CY_PG },
	/* F7 */ { AM_LINDY, K_SBC, 6, CY_M16 | CY_DPR | CY_SLOW },
	/* F8 */ { AM_IMP, K_FLAG, 2, 0x88 }, /* SED                    */
	/* F9 */ { AM_ABSY, K_SBC, 4, CY_M16 | CY_SLOW },
	/* FA */ { AM_IMP, K_PULL, 4, 2 }, /* PLX                    */
	/* FB */ { AM_IMP, K_XCE, 2, 0 }, /* XCE                    */
	/* FC */ { AM_IMP, K_JSRX, 8, 0 }, /* JSR (abs,X)            */
	/* FD */ { AM_ABSX, K_SBC, 4, CY_M16 | CY_SLOW },
	/* FE */ { AM_ABSX, K_INC, 7, CY_M2 },
	/* FF */ { AM_LONGX, K_SBC, 5, CY_M16 | CY_SLOW }
};

/* ---------------------------------------------------------------------- */
/* Interpreter                                                             */
/* ---------------------------------------------------------------------- */

/* Debug hook for the host harness; compiled out of normal builds. */
#ifdef SNES_CPU_TRACE
extern int g_snes_trace_on;
extern void snes_cpu_trace(uint8_t opcode, uint32_t address, const Cpu65816* c);
#endif

static SNES_NOINLINE void cpu65816_exec_generic(Cpu65816* c, uint8_t opcode) {
	const Op* e;
	uint32_t addr = 0;
	int pgx = 0;
	int cycles;
	int fast;
	uint8_t mode;
	uint8_t kind;
	uint8_t cf;

	e = &s_ops[opcode];
	mode = e->mode;
	kind = e->kind;
	cf = e->cf;
	cycles = e->cycles;
	fast = s_fast;

	/* Resolve the effective address for the memory modes. */
	if (mode >= AM_MEM_FIRST) {
		addr = ea(mode, &pgx);
	}

	switch (kind) {
		/* ---- accumulator/logic ALU ---------------------------------- */
		case K_ORA:
		case K_AND:
		case K_EOR: {
			int w = (c->p & F65816_M) == 0;
			uint16_t v = operand_read(mode, addr, w);

			if (w) {
				if (kind == K_ORA) {
					c->a |= v;
				} else if (kind == K_AND) {
					c->a &= v;
				} else {
					c->a ^= v;
				}
				set_nz16(c->a);
			} else {
				uint8_t r = (uint8_t)c->a;

				if (kind == K_ORA) {
					r |= (uint8_t)v;
				} else if (kind == K_AND) {
					r &= (uint8_t)v;
				} else {
					r ^= (uint8_t)v;
				}
				c->a = (uint16_t)((c->a & 0xFF00u) | r);
				set_nz8(r);
			}
			break;
		}
		case K_ADC: {
			int w = (c->p & F65816_M) == 0;

			do_adc(operand_read(mode, addr, w), w);
			break;
		}
		case K_SBC: {
			int w = (c->p & F65816_M) == 0;

			do_sbc(operand_read(mode, addr, w), w);
			break;
		}
		case K_CMP: {
			int w = (c->p & F65816_M) == 0;

			do_cmp(c->a, operand_read(mode, addr, w), w);
			break;
		}
		case K_LDA: {
			int w = (c->p & F65816_M) == 0;
			uint16_t v = operand_read(mode, addr, w);

			if (w) {
				c->a = v;
				set_nz16(v);
			} else {
				c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
				set_nz8((uint8_t)v);
			}
			break;
		}
		case K_BIT: {
			int w = (c->p & F65816_M) == 0;
			uint16_t v = operand_read(mode, addr, w);
			uint8_t p = (uint8_t)(c->p & ~(F65816_N | F65816_V | F65816_Z));

			/* Memory forms also copy N and V from the operand; the
			 * immediate form only affects Z. */
			if (mode != AM_IMM_M) {
				if (w) {
					if (v & 0x8000u) {
						p |= F65816_N;
					}
					if (v & 0x4000u) {
						p |= F65816_V;
					}
				} else {
					if (v & 0x80u) {
						p |= F65816_N;
					}
					if (v & 0x40u) {
						p |= F65816_V;
					}
				}
			}
			if (w) {
				if ((c->a & v) == 0) {
					p |= F65816_Z;
				}
			} else if ((c->a & v & 0xFFu) == 0) {
				p |= F65816_Z;
			}
			c->p = p;
			break;
		}

		/* ---- index loads / stores / compares ------------------------ */
		case K_LDX:
		case K_LDY:
		case K_CPX:
		case K_CPY: {
			int w = (c->p & F65816_X) == 0;
			uint16_t v = operand_read(mode, addr, w);
			uint16_t* reg = (kind == K_LDX || kind == K_CPX) ? &c->x : &c->y;

			if (kind == K_LDX || kind == K_LDY) {
				if (w) {
					*reg = v;
					set_nz16(v);
				} else {
					*reg = v & 0xFFu;
					set_nz8((uint8_t)v);
				}
			} else {
				do_cmp(*reg, v, w);
			}
			break;
		}
		case K_STA:
		case K_STZ:
		case K_STX:
		case K_STY: {
			int w;

			if (kind == K_STX || kind == K_STY) {
				w = (c->p & F65816_X) == 0;
			} else {
				w = (c->p & F65816_M) == 0;
			}
			if (w) {
				uint16_t v = (kind == K_STA) ? c->a
					: (kind == K_STZ)        ? 0
					: (kind == K_STX)        ? c->x
											 : c->y;
				wr16(addr, v);
			} else {
				uint8_t v = (kind == K_STA) ? (uint8_t)c->a
					: (kind == K_STZ)       ? 0
					: (kind == K_STX)       ? (uint8_t)c->x
											: (uint8_t)c->y;
				wr8(addr, v);
			}
			break;
		}

		/* ---- shifts, increments, test-and-modify -------------------- */
		case K_ASL:
		case K_LSR:
		case K_ROL:
		case K_ROR: {
			int op = (int)kind - (int)K_ASL;
			int w = (c->p & F65816_M) == 0;

			if (mode == AM_IMP) { /* accumulator form */
				uint16_t r = do_shift(op, c->a, w);

				c->a = w ? r : (uint16_t)((c->a & 0xFF00u) | (r & 0xFFu));
			} else {
				uint16_t v = w ? rd16(addr) : rd8(addr);
				uint16_t r = do_shift(op, v, w);

				if (w) {
					wr16(addr, r);
				} else {
					wr8(addr, (uint8_t)r);
				}
			}
			break;
		}
		case K_INC:
		case K_DEC: {
			int dec = (kind == K_DEC);

			if (mode == AM_IMP) { /* INA/DEA/INX/INY/DEX/DEY */
				if (cf == 0) {
					int w = (c->p & F65816_M) == 0;
					uint16_t r = do_incdec(dec, c->a, w);

					c->a = w ? r : (uint16_t)((c->a & 0xFF00u) | (r & 0xFFu));
				} else {
					int w = (c->p & F65816_X) == 0;
					uint16_t* reg = (cf == 1) ? &c->x : &c->y;
					uint16_t r = do_incdec(dec, *reg, w);

					*reg = w ? r : (r & 0xFFu);
				}
			} else {
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(addr) : rd8(addr);
				uint16_t r = do_incdec(dec, v, w);

				if (w) {
					wr16(addr, r);
				} else {
					wr8(addr, (uint8_t)r);
				}
			}
			break;
		}
		case K_TSB:
		case K_TRB: {
			int w = (c->p & F65816_M) == 0;
			uint16_t v = w ? rd16(addr) : rd8(addr);
			uint16_t r;
			uint8_t p = (uint8_t)(c->p & ~F65816_Z);

			if (w) {
				if ((v & c->a) == 0) {
					p |= F65816_Z;
				}
				r = (kind == K_TSB) ? (uint16_t)(v | c->a) : (uint16_t)(v & ~c->a);
			} else {
				if ((v & c->a & 0xFFu) == 0) {
					p |= F65816_Z;
				}
				r = (kind == K_TSB) ? (uint16_t)(v | (c->a & 0xFFu))
									: (uint16_t)(v & ~(c->a & 0xFFu));
			}
			c->p = p;
			if (w) {
				wr16(addr, r);
			} else {
				wr8(addr, (uint8_t)r);
			}
			break;
		}

		/* ---- flag, transfer and stack instructions ------------------- */
		case K_FLAG:
			if (cf & 0x80u) {
				c->p |= (cf & 0x7Fu);
			} else {
				c->p = (uint8_t)(c->p & ~(cf & 0x7Fu));
			}
			break;
		case K_XFER:
			switch (cf) {
				case 0: /* TAY */
					if (c->p & F65816_X) {
						c->y = c->a & 0xFFu;
						set_nz8((uint8_t)c->a);
					} else {
						c->y = c->a;
						set_nz16(c->a);
					}
					break;
				case 1: /* TAX */
					if (c->p & F65816_X) {
						c->x = c->a & 0xFFu;
						set_nz8((uint8_t)c->a);
					} else {
						c->x = c->a;
						set_nz16(c->a);
					}
					break;
				case 2: /* TSX */
					if (c->p & F65816_X) {
						c->x = c->s & 0xFFu;
						set_nz8((uint8_t)c->s);
					} else {
						c->x = c->s;
						set_nz16(c->s);
					}
					break;
				case 3: /* TYA */
					if (c->p & F65816_M) {
						c->a = (uint16_t)((c->a & 0xFF00u) | (c->y & 0xFFu));
						set_nz8((uint8_t)c->y);
					} else {
						c->a = c->y;
						set_nz16(c->y);
					}
					break;
				case 4: /* TXA */
					if (c->p & F65816_M) {
						c->a = (uint16_t)((c->a & 0xFF00u) | (c->x & 0xFFu));
						set_nz8((uint8_t)c->x);
					} else {
						c->a = c->x;
						set_nz16(c->x);
					}
					break;
				case 5: /* TXS */
					c->s = c->x;
					fix_emu_p();
					if (s_emulation) {
						c->s = (uint16_t)(0x0100u | (c->s & 0xFFu));
					}
					break;
				case 6: /* TXY */
					if (c->p & F65816_X) {
						c->y = c->x & 0xFFu;
						set_nz8((uint8_t)c->x);
					} else {
						c->y = c->x;
						set_nz16(c->x);
					}
					break;
				case 7: /* TYX */
					if (c->p & F65816_X) {
						c->x = c->y & 0xFFu;
						set_nz8((uint8_t)c->y);
					} else {
						c->x = c->y;
						set_nz16(c->y);
					}
					break;
				case 8: /* TDC */
					c->a = c->dp;
					set_nz16(c->dp);
					break;
				case 9: /* TCD */
					c->dp = c->a;
					break;
				case 10: /* TSC */
					c->a = c->s;
					set_nz16(c->s);
					break;
				default: /* TCS */
					c->s = c->a;
					if (s_emulation) {
						c->s = (uint16_t)(0x0100u | (c->s & 0xFFu));
					}
					break;
			}
			break;
		case K_PUSH:
			switch (cf) {
				case 0: /* PHA */
					if (c->p & F65816_M) {
						push8((uint8_t)c->a);
					} else {
						push16(c->a);
						cycles++;
					}
					break;
				case 1: /* PHP */
					push_p(1);
					break;
				case 2: /* PHX */
					if (c->p & F65816_X) {
						push8((uint8_t)c->x);
					} else {
						push16(c->x);
						cycles++;
					}
					break;
				case 3: /* PHY */
					if (c->p & F65816_X) {
						push8((uint8_t)c->y);
					} else {
						push16(c->y);
						cycles++;
					}
					break;
				case 4: /* PHB */
					push8(c->db);
					break;
				case 5: /* PHK */
					push8(c->pbr);
					break;
				default: /* PHD */
					push16(c->dp);
					break;
			}
			break;
		case K_PULL:
			switch (cf) {
				case 0: /* PLA */
					if (c->p & F65816_M) {
						uint8_t v = pull8();

						c->a = (uint16_t)((c->a & 0xFF00u) | v);
						set_nz8(v);
					} else {
						c->a = pull16();
						set_nz16(c->a);
						cycles++;
					}
					break;
				case 1: /* PLP */
					c->p = pull8();
					fix_emu_p();
					fix_index();
					break;
				case 2: /* PLX */
					if (c->p & F65816_X) {
						uint8_t v = pull8();

						c->x = v;
						set_nz8(v);
					} else {
						c->x = pull16();
						set_nz16(c->x);
						cycles++;
					}
					break;
				case 3: /* PLY */
					if (c->p & F65816_X) {
						uint8_t v = pull8();

						c->y = v;
						set_nz8(v);
					} else {
						c->y = pull16();
						set_nz16(c->y);
						cycles++;
					}
					break;
				case 4: /* PLB */
					c->db = pull8();
					break;
				default: /* PLD */
					c->dp = pull16();
					set_nz16(c->dp);
					break;
			}
			break;

		/* ---- REP / SEP ---------------------------------------------- */
		case K_REP: {
			uint8_t m = fetch8();

			if (cf) {
				c->p |= m;
			} else {
				c->p = (uint8_t)(c->p & ~m);
			}
			fix_emu_p();
			fix_index();
			break;
		}

		/* ---- branches ------------------------------------------------ */
		case K_COND: {
			int8_t d = (int8_t)fetch8();
			int taken = (((c->p & s_cond_mask[cf]) != 0) == ((cf & 1) != 0));

			if (taken) {
				uint16_t old = c->pc;
				int len = -2 - (int)d;

				c->pc = (uint16_t)(c->pc + d);
				cycles++;
				if (s_emulation && ((old ^ c->pc) & 0xFF00u)) {
					cycles++;
				}
				if (len == 2 || len == 3) {
					if (is_idle_read_fast(c->pbr, c->pc, len, c)) {
						/* idle wait loop: skip to the end of the segment */
						c->budget = 0;
					}
				}
			}
			break;
		}
		case K_BRA: {
			int8_t d = (int8_t)fetch8();
			uint16_t old = c->pc;

			c->pc = (uint16_t)(c->pc + d);
			cycles++;
			if (s_emulation && ((old ^ c->pc) & 0xFF00u)) {
				cycles++;
			}
			break;
		}
		case K_BRL: {
			int16_t d = (int16_t)fetch16();

			c->pc = (uint16_t)(c->pc + d);
			break;
		}

		/* ---- jumps and subroutines ----------------------------------- */
		case K_JMP:
			c->pc = fetch16();
			break;
		case K_JML: {
			uint32_t t = fetch24();

			cpu_set_pbr((uint8_t)(t >> 16));
			c->pc = (uint16_t)t;
			break;
		}
		case K_JMPI: {
			uint16_t off = fetch16();

			c->pc = rd16_ptr(off, 0); /* pointer lives in bank 0 */
			break;
		}
		case K_JMPX: {
			uint16_t off = fetch16();

			c->pc = rd16_ptr(((uint32_t)c->pbr << 16) | (uint16_t)(off + c->x), 0);
			break;
		}
		case K_JMPL: {
			uint16_t off = fetch16();
			uint32_t t = rd24(off); /* pointer lives in bank 0 */

			cpu_set_pbr((uint8_t)(t >> 16));
			c->pc = (uint16_t)t;
			break;
		}
		case K_JSR: {
			uint16_t target = fetch16();

			push16((uint16_t)(c->pc - 1));
			c->pc = target;
			break;
		}
		case K_JSL: {
			uint32_t target = fetch24();

			push8(c->pbr);
			push16((uint16_t)(c->pc - 1));
			cpu_set_pbr((uint8_t)(target >> 16));
			c->pc = (uint16_t)target;
			break;
		}
		case K_JSRX: {
			uint16_t off = fetch16();
			uint16_t target = rd16_ptr(((uint32_t)c->pbr << 16) | (uint16_t)(off + c->x), 0);

			push16((uint16_t)(c->pc - 1));
			c->pc = target;
			break;
		}
		case K_RTS:
			c->pc = (uint16_t)(pull16() + 1);
			break;
		case K_RTL:
			c->pc = (uint16_t)(pull16() + 1);
			cpu_set_pbr(pull8());
			break;
		case K_RTI: {
			uint8_t p = pull8();

			if (s_emulation) {
				p |= (F65816_M | F65816_X);
			}
			c->p = p;
			c->pc = pull16();
			if (!s_emulation) {
				cpu_set_pbr(pull8());
				cycles++; /* native RTI pushes the program bank too */
			}
			fix_index();
			break;
		}

		/* ---- software exceptions ------------------------------------- */
		case K_BRK:
			fetch8(); /* signature byte (skipped by the return) */
			enter_exception(cf ? 0xFFE4u : 0xFFE6u, cf ? 0xFFF4u : 0xFFFEu, 1);
			cycles = s_emulation ? 7 : 8;
			break;

		/* ---- block move (one byte per pass; PC rewinds to repeat) ---- */
		case K_MVN: {
			uint8_t dst = fetch8();
			uint8_t src = fetch8();
			uint8_t v;

			c->db = dst;
			v = rd8(((uint32_t)src << 16) | c->x);
			wr8(((uint32_t)dst << 16) | c->y, v);
			/* cf = 1: MVN (opcode 54) advances X/Y; cf = 0: MVP (44) */
			if (c->p & F65816_X) {
				if (cf) {
					c->x = (uint16_t)((c->x + 1u) & 0xFFu);
					c->y = (uint16_t)((c->y + 1u) & 0xFFu);
				} else {
					c->x = (uint16_t)((c->x - 1u) & 0xFFu);
					c->y = (uint16_t)((c->y - 1u) & 0xFFu);
				}
			} else {
				if (cf) {
					c->x++;
					c->y++;
				} else {
					c->x--;
					c->y--;
				}
			}
			c->a--;
			if (c->a != 0xFFFFu) {
				c->pc = (uint16_t)(c->pc - 3); /* repeat the opcode */
			}
			break;
		}

		/* ---- pushes of immediates ------------------------------------ */
		case K_PEA: {
			uint16_t v = fetch16();

			push16(v);
			break;
		}
		case K_PEI: {
			uint16_t v = rd16_ptr((uint16_t)(c->dp + fetch8()), s_emulation && (c->dp & 0xFFu) == 0);

			push16(v);
			if (c->dp & 0xFFu) {
				cycles++; /* direct page low byte non-zero */
			}
			break;
		}
		case K_PER: {
			int16_t d = (int16_t)fetch16();

			push16((uint16_t)(c->pc + d));
			break;
		}

		/* ---- control ------------------------------------------------ */
		case K_XBA: {
			uint16_t a = c->a;

			c->a = (uint16_t)((a << 8) | (a >> 8));
			set_nz8((uint8_t)c->a);
			break;
		}
		case K_XCE: {
			int new_e = (c->p & F65816_C) != 0;

			c->p = (uint8_t)((c->p & ~F65816_C) | (s_emulation ? F65816_C : 0));
			s_emulation = (uint8_t)new_e;
			if (s_emulation) {
				c->p |= (F65816_M | F65816_X);
				c->s = (uint16_t)(0x0100u | (c->s & 0xFFu));
			}
			fix_index();
			break;
		}
		case K_WAI:
			c->waiting = 1;
			break;
		case K_STP:
			c->halted = 1;
			break;
		case K_NOP:
			break;
		default: /* K_WDM: reserved opcode, one signature byte */
			(void)fetch8();
			break;
	}

	/* Cycle modifiers (operand modes only; implied/branch kinds
	 * carry sub-codes in `cf` instead of CY_* bits). */
	if (mode != AM_IMP && mode != AM_REL && mode != AM_RELL) {
		if ((cf & CY_M16) && !(c->p & F65816_M)) {
			cycles++;
		}
		if ((cf & CY_X16) && !(c->p & F65816_X)) {
			cycles++;
		}
		if ((cf & CY_M2) && !(c->p & F65816_M)) {
			cycles += 2;
		}
		if ((cf & CY_DPR) && (c->dp & 0xFFu)) {
			cycles++;
		}
		if (cf & CY_SLOW) {
			cycles++;
		}
		if ((cf & CY_PG) && pgx) {
			cycles++;
		}
	}

	/* The budget may go slightly negative here; snes.c carries the
	 * overflow into the following segment (see README timing model). */
	c->budget -= cycles * (fast ? 6 : 8);
}

void cpu65816_run(void) {
	Cpu65816* c = &g_snes.cpu;

	for (;;) {
		int fast;
		uint8_t opcode;

		if (c->halted) {
			return;
		}

		/* WAI: sleep until an interrupt request shows up; the normal
		 * interrupt rules then decide whether it is serviced. */
		if (c->waiting) {
			if (!c->nmi_pending && !c->irq_line) {
				return;
			}
			c->waiting = 0;
		}
		if (c->nmi_pending) {
			c->nmi_pending = 0;
			fast = s_fast;
			enter_exception(0xFFEAu, 0xFFFAu, 0);
			c->budget -= (s_emulation ? 7 : 8) * (fast ? 6 : 8);
			continue;
		}
		if (c->irq_line && !(c->p & F65816_I)) {
			fast = s_fast;
			enter_exception(0xFFEEu, 0xFFFEu, 0);
			c->budget -= (s_emulation ? 7 : 8) * (fast ? 6 : 8);
			continue;
		}
		if (c->budget <= 0) {
			return;
		}

		opcode = fetch8();
#ifdef SNES_CPU_TRACE
		if (g_snes_trace_on) {
			snes_cpu_trace(opcode, ((uint32_t)c->pbr << 16) | (uint16_t)(c->pc - 1), c);
		}
#endif
#ifndef SNES_CPU_TRACE
		/* Fast path for the most frequent 65C816 opcodes in SMW-style
		 * code: avoids the Op table lookup + ea()/kind dispatch switches.
		 * Cycle modifiers mirror the generic path exactly. */
		fast = s_fast;
		switch (opcode) {
			case 0xA5: { /* LDA dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 3 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x85: { /* STA dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_M) == 0;
				int cy = 3 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					wr16(ad, c->a);
				} else {
					wr8(ad, (uint8_t)c->a);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x8D: { /* STA abs */
				uint32_t ad = ((uint32_t)c->db << 16) | fetch16();
				int w = (c->p & F65816_M) == 0;
				int cy = 4 + (w ? 1 : 0);

				if (w) {
					wr16(ad, c->a);
				} else {
					wr8(ad, (uint8_t)c->a);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xBD: { /* LDA abs,X */
				uint16_t base = fetch16();
				uint32_t ad = ((uint32_t)c->db << 16) | (uint16_t)(base + c->x);
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 5 + (w ? 1 : 0); /* base 4 + CY_SLOW */

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x9D: { /* STA abs,X */
				uint16_t base = fetch16();
				uint32_t ad = ((uint32_t)c->db << 16) | (uint16_t)(base + c->x);
				int w = (c->p & F65816_M) == 0;
				int cy = 5 + (w ? 1 : 0);

				if (w) {
					wr16(ad, c->a);
				} else {
					wr8(ad, (uint8_t)c->a);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x1D: { /* ORA abs,X */
				uint16_t base = fetch16();
				uint32_t ad = ((uint32_t)c->db << 16) | (uint16_t)(base + c->x);
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 5 + (w ? 1 : 0);

				if (w) {
					c->a |= v;
					set_nz16(c->a);
				} else {
					uint8_t r = (uint8_t)((uint8_t)c->a | (uint8_t)v);

					c->a = (uint16_t)((c->a & 0xFF00u) | r);
					set_nz8(r);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xA9: { /* LDA #imm */
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? fetch16() : fetch8();
				int cy = 2 + (w ? 1 : 0);

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xC9: { /* CMP #imm */
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? fetch16() : fetch8();
				int cy = 2 + (w ? 1 : 0);

				do_cmp(c->a, v, w);
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x29: { /* AND #imm */
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? fetch16() : fetch8();
				int cy = 2 + (w ? 1 : 0);

				if (w) {
					c->a &= v;
					set_nz16(c->a);
				} else {
					uint8_t r = (uint8_t)((uint8_t)c->a & (uint8_t)v);

					c->a = (uint16_t)((c->a & 0xFF00u) | r);
					set_nz8(r);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x0A:
			case 0x4A: { /* ASL A / LSR A */
				int w = (c->p & F65816_M) == 0;
				uint16_t r = do_shift(opcode == 0x4A ? 1 : 0, c->a, w);

				c->a = w ? r : (uint16_t)((c->a & 0xFF00u) | (r & 0xFFu));
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			}
			case 0xC8:
			case 0xE8:
			case 0xCA:
			case 0x88: { /* INY/INX/DEX/DEY */
				int dec = (opcode == 0xCA || opcode == 0x88);
				int w = (c->p & F65816_X) == 0;
				uint16_t* reg = (opcode == 0xC8 || opcode == 0x88) ? &c->y : &c->x;
				uint16_t r = do_incdec(dec, *reg, w);

				*reg = w ? r : (uint16_t)(r & 0xFFu);
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			}
			case 0xC2:
			case 0xE2: { /* REP / SEP */
				uint8_t m = fetch8();

				if (opcode == 0xE2) {
					c->p |= m;
				} else {
					c->p = (uint8_t)(c->p & ~m);
				}
				fix_emu_p();
				fix_index();
				c->budget -= 3 * (fast ? 6 : 8);
				continue;
			}
			case 0x60: /* RTS */
				c->pc = (uint16_t)(pull16() + 1);
				c->budget -= 6 * (fast ? 6 : 8);
				continue;
			case 0x20: { /* JSR */
				uint16_t target = fetch16();

				push16((uint16_t)(c->pc - 1));
				c->pc = target;
				c->budget -= 6 * (fast ? 6 : 8);
				continue;
			}
			case 0xF0:
			case 0xD0:
			case 0x10:
			case 0x30:
			case 0x90:
			case 0xB0: { /* BEQ/BNE/BPL/BMI/BCC/BCS */
				int8_t d = (int8_t)fetch8();
				uint8_t mask = (opcode == 0xF0 || opcode == 0xD0) ? F65816_Z
					: (opcode == 0x10 || opcode == 0x30)          ? F65816_N
																  : F65816_C;
				int want = (opcode == 0xF0 || opcode == 0x30 || opcode == 0xB0);
				int taken = (((c->p & mask) != 0) == (want != 0));
				int cy = 2;

				if (taken) {
					uint16_t old = c->pc;
					int len = -2 - (int)d;

					c->pc = (uint16_t)(c->pc + d);
					cy++;
					if (s_emulation && ((old ^ c->pc) & 0xFF00u)) {
						cy++;
					}
					if ((len == 2 || len == 3) && is_idle_read_fast(c->pbr, c->pc, len, c)) {
						c->budget = 0;
					}
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xCD: { /* CMP abs */
				uint32_t ad = ((uint32_t)c->db << 16) | fetch16();
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);

				do_cmp(c->a, v, w);
				c->budget -= (4 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			case 0xAD: { /* LDA abs */
				uint32_t ad = ((uint32_t)c->db << 16) | fetch16();
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= (4 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			case 0xEB: { /* XBA */
				uint16_t a = c->a;

				c->a = (uint16_t)((a << 8) | (a >> 8));
				set_nz8((uint8_t)c->a);
				c->budget -= 3 * (fast ? 6 : 8);
				continue;
			}
			case 0xA6: { /* LDX dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_X) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 3 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					c->x = v;
					set_nz16(v);
				} else {
					c->x = (uint16_t)(v & 0xFFu);
					set_nz8((uint8_t)v);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xA7: { /* LDA [dp] */
				uint32_t ad = rd24((uint16_t)(c->dp + fetch8()));
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 6 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xB7: { /* LDA [dp],Y */
				uint32_t ad = (rd24((uint16_t)(c->dp + fetch8())) + c->y) & 0xFFFFFFu;
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 7 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x86: { /* STX dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_X) == 0;
				int cy = 3 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					wr16(ad, c->x);
				} else {
					wr8(ad, (uint8_t)c->x);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x97: { /* STA [dp],Y */
				uint32_t ad = (rd24((uint16_t)(c->dp + fetch8())) + c->y) & 0xFFFFFFu;
				int w = (c->p & F65816_M) == 0;
				int cy = 6 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					wr16(ad, c->a);
				} else {
					wr8(ad, (uint8_t)c->a);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x9F: { /* STA long,X */
				uint32_t ad = (fetch24() + c->x) & 0xFFFFFFu;
				int w = (c->p & F65816_M) == 0;

				if (w) {
					wr16(ad, c->a);
				} else {
					wr8(ad, (uint8_t)c->a);
				}
				c->budget -= (5 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			case 0x1A: { /* INC A */
				int w = (c->p & F65816_M) == 0;
				uint16_t r = do_incdec(0, c->a, w);

				c->a = w ? r : (uint16_t)((c->a & 0xFF00u) | (r & 0xFFu));
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			}
			case 0xEA: /* NOP */
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			/* ---- flag set/clear ---------------------------------- */
			case 0x18: /* CLC */
				c->p = (uint8_t)(c->p & ~F65816_C);
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0x38: /* SEC */
				c->p |= F65816_C;
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0x58: /* CLI */
				c->p = (uint8_t)(c->p & ~F65816_I);
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0x78: /* SEI */
				c->p |= F65816_I;
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0xB8: /* CLV */
				c->p = (uint8_t)(c->p & ~F65816_V);
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0xD8: /* CLD */
				c->p = (uint8_t)(c->p & ~F65816_D);
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0xF8: /* SED */
				c->p |= F65816_D;
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			/* ---- register transfers ------------------------------ */
			case 0xA8: /* TAY */
				if (c->p & F65816_X) {
					c->y = (uint16_t)(c->a & 0xFFu);
					set_nz8((uint8_t)c->a);
				} else {
					c->y = c->a;
					set_nz16(c->a);
				}
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0xAA: /* TAX */
				if (c->p & F65816_X) {
					c->x = (uint16_t)(c->a & 0xFFu);
					set_nz8((uint8_t)c->a);
				} else {
					c->x = c->a;
					set_nz16(c->a);
				}
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0x8A: /* TXA */
				if (c->p & F65816_M) {
					c->a = (uint16_t)((c->a & 0xFF00u) | (c->x & 0xFFu));
					set_nz8((uint8_t)c->x);
				} else {
					c->a = c->x;
					set_nz16(c->x);
				}
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0x98: /* TYA */
				if (c->p & F65816_M) {
					c->a = (uint16_t)((c->a & 0xFF00u) | (c->y & 0xFFu));
					set_nz8((uint8_t)c->y);
				} else {
					c->a = c->y;
					set_nz16(c->y);
				}
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0x9B: /* TXY */
				if (c->p & F65816_X) {
					c->y = (uint16_t)(c->x & 0xFFu);
					set_nz8((uint8_t)c->x);
				} else {
					c->y = c->x;
					set_nz16(c->x);
				}
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			case 0xBB: /* TYX */
				if (c->p & F65816_X) {
					c->x = (uint16_t)(c->y & 0xFFu);
					set_nz8((uint8_t)c->y);
				} else {
					c->x = c->y;
					set_nz16(c->y);
				}
				c->budget -= 2 * (fast ? 6 : 8);
				continue;
			/* ---- index immediates / compares ---------------------- */
			case 0xA0:
			case 0xA2: { /* LDY #imm / LDX #imm */
				int w = (c->p & F65816_X) == 0;
				uint16_t v = w ? fetch16() : fetch8();
				int cy = 2 + (w ? 1 : 0);

				if (opcode == 0xA0) {
					if (w) {
						c->y = v;
						set_nz16(v);
					} else {
						c->y = (uint16_t)(v & 0xFFu);
						set_nz8((uint8_t)v);
					}
				} else {
					if (w) {
						c->x = v;
						set_nz16(v);
					} else {
						c->x = (uint16_t)(v & 0xFFu);
						set_nz8((uint8_t)v);
					}
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0xC0:
			case 0xE0: { /* CPY #imm / CPX #imm */
				int w = (c->p & F65816_X) == 0;
				uint16_t v = w ? fetch16() : fetch8();

				do_cmp(opcode == 0xC0 ? c->y : c->x, v, w);
				c->budget -= (2 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			/* ---- absolute/absolute,Y stores/loads ----------------- */
			case 0x8C:
			case 0x8E:
			case 0x9C: { /* STY abs / STX abs / STZ abs */
				uint32_t ad = ((uint32_t)c->db << 16) | fetch16();
				int w = (opcode == 0x9C) ? ((c->p & F65816_M) == 0) : ((c->p & F65816_X) == 0);

				if (w) {
					wr16(ad, (opcode == 0x8C) ? c->y : (opcode == 0x8E) ? c->x
					                                                    : 0u);
				} else {
					wr8(ad, (uint8_t)((opcode == 0x8C) ? c->y : (opcode == 0x8E) ? c->x
					                                                             : 0u));
				}
				c->budget -= (4 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			case 0x64: { /* STZ dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_M) == 0;
				int cy = 3 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					wr16(ad, 0);
				} else {
					wr8(ad, 0);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			case 0x99: { /* STA abs,Y */
				uint16_t base = fetch16();
				uint32_t ad = ((uint32_t)c->db << 16) | (uint16_t)(base + c->y);
				int w = (c->p & F65816_M) == 0;

				if (w) {
					wr16(ad, c->a);
				} else {
					wr8(ad, (uint8_t)c->a);
				}
				c->budget -= (5 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			case 0xB9: { /* LDA abs,Y */
				uint16_t base = fetch16();
				uint32_t ad = ((uint32_t)c->db << 16) | (uint16_t)(base + c->y);
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);

				if (w) {
					c->a = v;
					set_nz16(v);
				} else {
					c->a = (uint16_t)((c->a & 0xFF00u) | (v & 0xFFu));
					set_nz8((uint8_t)v);
				}
				c->budget -= (5 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			/* ---- direct-page read-modify-write -------------------- */
			case 0xC6:
			case 0xE6: { /* DEC dp / INC dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				uint16_t r = do_incdec(opcode == 0xC6, v, w);
				int cy = 5 + (w ? 2 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				if (w) {
					wr16(ad, r);
				} else {
					wr8(ad, (uint8_t)r);
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			/* ---- jumps / branches --------------------------------- */
			case 0x4C: /* JMP abs */
				c->pc = fetch16();
				c->budget -= 3 * (fast ? 6 : 8);
				continue;
			case 0x80: { /* BRA */
				int8_t d = (int8_t)fetch8();
				uint16_t old = c->pc;
				int cy = 3;

				c->pc = (uint16_t)(old + d);
				if (s_emulation && ((old ^ c->pc) & 0xFF00u)) {
					cy++;
				}
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			/* ---- stack -------------------------------------------- */
			case 0x48: /* PHA */
				if (c->p & F65816_M) {
					push8((uint8_t)c->a);
				} else {
					push16(c->a);
				}
				c->budget -= ((c->p & F65816_M) ? 3 : 4) * (fast ? 6 : 8);
				continue;
			case 0x68: { /* PLA */
				if (c->p & F65816_M) {
					uint8_t v = pull8();

					c->a = (uint16_t)((c->a & 0xFF00u) | v);
					set_nz8(v);
					c->budget -= 4 * (fast ? 6 : 8);
				} else {
					uint16_t v = pull16();

					c->a = v;
					set_nz16(v);
					c->budget -= 5 * (fast ? 6 : 8);
				}
				continue;
			}
			case 0x5A: /* PHY */
				if (c->p & F65816_X) {
					push8((uint8_t)c->y);
				} else {
					push16(c->y);
				}
				c->budget -= ((c->p & F65816_X) ? 3 : 4) * (fast ? 6 : 8);
				continue;
			case 0x7A: { /* PLY */
				if (c->p & F65816_X) {
					uint8_t v = pull8();

					c->y = v;
					set_nz8(v);
					c->budget -= 4 * (fast ? 6 : 8);
				} else {
					uint16_t v = pull16();

					c->y = v;
					set_nz16(v);
					c->budget -= 5 * (fast ? 6 : 8);
				}
				continue;
			}
			/* ---- ADC immediate / direct --------------------------- */
			case 0x69: { /* ADC #imm */
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? fetch16() : fetch8();

				do_adc(v, w);
				c->budget -= (2 + (w ? 1 : 0)) * (fast ? 6 : 8);
				continue;
			}
			case 0x65: { /* ADC dp */
				uint16_t ad = (uint16_t)(c->dp + fetch8());
				int w = (c->p & F65816_M) == 0;
				uint16_t v = w ? rd16(ad) : rd8(ad);
				int cy = 3 + (w ? 1 : 0) + ((c->dp & 0xFFu) ? 1 : 0);

				do_adc(v, w);
				c->budget -= cy * (fast ? 6 : 8);
				continue;
			}
			default:
				break;
		}
#endif
		cpu65816_exec_generic(c, opcode);
		continue;
	}
}

void cpu65816_reset(void) {
	cpu_page_map_build();
	Cpu65816* c = &g_snes.cpu;

	s_emulation = 1;
	c->p = (uint8_t)(F65816_M | F65816_X | F65816_I);
	c->s = 0x01FFu;
	c->dp = 0;
	cpu_set_pbr(0);
	c->db = 0;
	c->a = 0;
	c->x = 0;
	c->y = 0;
	c->waiting = 0;
	c->halted = 0;
	c->nmi_pending = 0;
	c->irq_line = 0;
	c->budget = 0;
	c->pc = (uint16_t)(snes_bus_read(0x00FFFCu) | ((uint16_t)snes_bus_read(0x00FFFDu) << 8));
}
