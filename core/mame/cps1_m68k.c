#include "cps1.h"

#if defined(__GNUC__)
	#define M68K_FAST_INLINE static __attribute__((always_inline)) inline
	#define M68K_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
	#define M68K_FAST_INLINE static __forceinline
	#define M68K_NOINLINE __declspec(noinline)
#else
	#define M68K_FAST_INLINE static inline
	#define M68K_NOINLINE
#endif

static M68K_NOINLINE uint8_t cpu_read8(uint32_t address) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr < CPS1_MAIN_ROM_SIZE) {
		if ((g_cps1.main_rom != NULL) && (addr < g_cps1.main_rom_size)) {
			return g_cps1.main_rom[addr ^ 1u];
		}
		return 0xFF;
	}
	if (addr >= 0xFF0000u) {
		return g_cps1.workram[(addr ^ 1u) & 0xFFFFu];
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		uint16_t word = g_cps1.gfxram[(addr - 0x900000u) >> 1];

		return (addr & 1u) ? (uint8_t)word : (uint8_t)(word >> 8);
	}
	return cps1_read8(addr);
}

static M68K_NOINLINE uint16_t cpu_read16(uint32_t address) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr < CPS1_MAIN_ROM_SIZE) {
		if ((g_cps1.main_rom != NULL) && ((addr + 1u) < g_cps1.main_rom_size)) {
			if ((addr & 1u) == 0u) {
				return *(const uint16_t*)(const void*)(g_cps1.main_rom + addr);
			}
			return (uint16_t)(((uint16_t)g_cps1.main_rom[addr ^ 1u] << 8) | g_cps1.main_rom[(addr + 1u) ^ 1u]);
		}
		return 0xFFFF;
	}
	if (addr >= 0xFF0000u) {
		uint32_t i = addr & 0xFFFFu;

		if ((i & 1u) == 0u) {
			return *(const uint16_t*)(const void*)(g_cps1.workram + i);
		}
		return (uint16_t)(((uint16_t)g_cps1.workram[(i ^ 1u) & 0xFFFFu] << 8) | g_cps1.workram[((i + 1u) ^ 1u) & 0xFFFFu]);
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		return g_cps1.gfxram[(addr - 0x900000u) >> 1];
	}
	return cps1_read16(addr);
}

static M68K_NOINLINE uint32_t cpu_read32(uint32_t address) {
	uint32_t addr = address & 0xFFFFFFu;

	if ((addr < CPS1_MAIN_ROM_SIZE) && (g_cps1.main_rom != NULL) && ((addr + 3u) < g_cps1.main_rom_size)) {
		if ((addr & 1u) == 0u) {
			const uint16_t* p = (const uint16_t*)(const void*)(g_cps1.main_rom + addr);

			return ((uint32_t)p[0] << 16) | (uint32_t)p[1];
		}
		return ((uint32_t)cpu_read16(addr) << 16) | cpu_read16(addr + 2u);
	}
	if ((addr >= 0xFF0000u) && ((addr & 0xFFFFu) <= 0xFFFCu)) {
		uint32_t i = addr & 0xFFFFu;

		if ((i & 1u) == 0u) {
			const uint16_t* p = (const uint16_t*)(const void*)(g_cps1.workram + i);

			return ((uint32_t)p[0] << 16) | (uint32_t)p[1];
		}
		return ((uint32_t)cpu_read16(addr) << 16) | cpu_read16(addr + 2u);
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFCu)) {
		uint32_t i = (addr - 0x900000u) >> 1;

		return ((uint32_t)g_cps1.gfxram[i] << 16) | (uint32_t)g_cps1.gfxram[i + 1u];
	}
	return cps1_read32(addr);
}

static M68K_NOINLINE void cpu_write8(uint32_t address, uint8_t value) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr >= 0xFF0000u) {
		g_cps1.workram[(addr ^ 1u) & 0xFFFFu] = value;
		return;
	}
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
	cps1_write8(addr, value);
}

static M68K_NOINLINE void cpu_write16(uint32_t address, uint16_t value) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr >= 0xFF0000u) {
		uint32_t i = addr & 0xFFFFu;

		if ((i & 1u) == 0u) {
			*(uint16_t*)(void*)(g_cps1.workram + i) = value;
			return;
		}
		g_cps1.workram[(i ^ 1u) & 0xFFFFu] = (uint8_t)(value >> 8);
		g_cps1.workram[((i + 1u) ^ 1u) & 0xFFFFu] = (uint8_t)value;
		return;
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		g_cps1.gfxram[(addr - 0x900000u) >> 1] = value;
		return;
	}
	cps1_write16(addr, value);
}

static M68K_NOINLINE void cpu_write32(uint32_t address, uint32_t value) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr >= 0xFF0000u) {
		uint32_t i = addr & 0xFFFFu;

		if ((i & 1u) == 0u) {
			uint16_t* p = (uint16_t*)(void*)(g_cps1.workram + i);

			p[0] = (uint16_t)(value >> 16);
			p[1] = (uint16_t)value;
			return;
		}
		cpu_write16(addr, (uint16_t)(value >> 16));
		cpu_write16(addr + 2u, (uint16_t)value);
		return;
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFEu)) {
		uint32_t i = (addr - 0x900000u) >> 1;

		g_cps1.gfxram[i] = (uint16_t)(value >> 16);
		g_cps1.gfxram[i + 1u] = (uint16_t)value;
		return;
	}
	cps1_write32(addr, value);
}

#define md_read8 cpu_read8
#define md_read16 cpu_read16
#define md_read32 cpu_read32
#define md_write8 cpu_write8
#define md_write16 cpu_write16
#define md_write32 cpu_write32

static uint8_t m68k_cond_lut[16][32];
static const uint8_t* m68k_fast_rom;
static uint32_t m68k_fast_rom_limit;
static uint8_t m68k_tst_flags8[256];
static uint32_t m68k_sched_loop_pc;
static uint32_t m68k_fill_loop_pc;
static uint32_t m68k_test_loop_pcs[4];
static int m68k_test_loop_count;
static uint32_t m68k_trap4_handler_pc;
static uint32_t m68k_trap4_handler_next_pc;

static inline int m68k_workram_range(uint32_t addr, uint32_t length) {
	uint32_t a = addr & 0xFFFFFFu;

	return (a >= 0xFF0000u) && (((a & 0xFFFFu) + length) <= 0x10000u);
}

enum {
	EA_DN = 0,
	EA_AN,
	EA_MEM,
	EA_IMM
};

typedef struct
{
	int kind;
	int reg;
	uint32_t addr;
	uint32_t imm;
} EA;

static inline uint32_t size_mask(int size) {
	switch (size) {
		case 0:
			return 0x000000FFu;
		case 1:
			return 0x0000FFFFu;
		default:
			return 0xFFFFFFFFu;
	}
}

static inline uint32_t size_sign(int size) {
	switch (size) {
		case 0:
			return 0x00000080u;
		case 1:
			return 0x00008000u;
		default:
			return 0x80000000u;
	}
}

static inline int size_step(int size) {
	return 1 << size;
}

static inline int flag_get(M68K* cpu, int flag) {
	return (cpu->sr & flag) != 0;
}

static inline void flag_set(M68K* cpu, int flag, int value) {
	uint32_t f = (uint32_t)flag;
	cpu->sr = (cpu->sr & ~f) | (((uint32_t) - (int32_t)(value != 0)) & f);
}

static inline uint16_t fetch16(M68K* cpu) {
	uint16_t value = md_read16(cpu->pc);
	cpu->pc += 2;
	cpu->cycles += 4;
	return value;
}

static inline uint32_t fetch32(M68K* cpu) {
	uint32_t hi = fetch16(cpu);
	uint32_t lo = fetch16(cpu);
	return (hi << 16) | lo;
}

static void push16(M68K* cpu, uint16_t value) {
	cpu->a[7] -= 2;
	md_write16(cpu->a[7], value);
}

static void push32(M68K* cpu, uint32_t value) {
	cpu->a[7] -= 4;
	md_write32(cpu->a[7], value);
}

static uint16_t pop16(M68K* cpu) {
	uint16_t value = md_read16(cpu->a[7]);
	cpu->a[7] += 2;
	return value;
}

static uint32_t pop32(M68K* cpu) {
	uint32_t value = md_read32(cpu->a[7]);
	cpu->a[7] += 4;
	return value;
}

static EA ea_parse(M68K* cpu, int mode, int reg, int size) {
	EA ea;
	ea.kind = EA_MEM;
	ea.reg = reg;
	ea.addr = 0;
	ea.imm = 0;

	switch (mode) {
		case 0:
			ea.kind = EA_DN;
			break;
		case 1:
			ea.kind = EA_AN;
			ea.addr = cpu->a[reg];
			break;
		case 2:
			ea.addr = cpu->a[reg];
			break;
		case 3: {
			int step = size_step(size);
			if ((size == 0) && (reg == 7)) {
				step = 2;
			}
			ea.addr = cpu->a[reg];
			cpu->a[reg] += step;
			break;
		}
		case 4: {
			int step = size_step(size);
			if ((size == 0) && (reg == 7)) {
				step = 2;
			}
			cpu->a[reg] -= step;
			ea.addr = cpu->a[reg];
			break;
		}
		case 5: {
			int16_t disp = (int16_t)fetch16(cpu);
			ea.addr = cpu->a[reg] + (int32_t)disp;
			break;
		}
		case 6: {
			uint16_t ext = fetch16(cpu);
			int32_t idx;
			int32_t disp = (int8_t)(ext & 0xFF);

			if (ext & 0x8000) {
				idx = (int32_t)cpu->a[(ext >> 12) & 7];
			} else {
				idx = (int32_t)cpu->d[(ext >> 12) & 7];
			}

			if ((ext & 0x0800) == 0) {
				idx = (int16_t)idx;
			}

			ea.addr = cpu->a[reg] + idx + disp;
			break;
		}
		case 7:
			switch (reg) {
				case 0:
					ea.addr = (uint32_t)(int32_t)(int16_t)fetch16(cpu);
					break;
				case 1:
					ea.addr = fetch32(cpu);
					break;
				case 2: {
					uint32_t base = cpu->pc;
					int16_t disp = (int16_t)fetch16(cpu);
					ea.addr = base + (int32_t)disp;
					break;
				}
				case 3: {
					uint32_t base = cpu->pc;
					uint16_t ext = fetch16(cpu);
					int32_t idx;
					int32_t disp = (int8_t)(ext & 0xFF);

					if (ext & 0x8000) {
						idx = (int32_t)cpu->a[(ext >> 12) & 7];
					} else {
						idx = (int32_t)cpu->d[(ext >> 12) & 7];
					}

					if ((ext & 0x0800) == 0) {
						idx = (int16_t)idx;
					}

					ea.addr = base + idx + disp;
					break;
				}
				case 4:
					ea.kind = EA_IMM;
					if (size == 0) {
						ea.imm = fetch16(cpu) & 0xFF;
					} else if (size == 1) {
						ea.imm = fetch16(cpu);
					} else {
						ea.imm = fetch32(cpu);
					}
					break;
				default:
					break;
			}
			break;
		default:
			break;
	}

	return ea;
}

static uint32_t ea_read(M68K* cpu, const EA* ea, int size) {
	uint32_t mask = size_mask(size);
	uint32_t value = 0;

	switch (ea->kind) {
		case EA_DN:
			value = cpu->d[ea->reg];
			break;
		case EA_AN:
			value = cpu->a[ea->reg];
			break;
		case EA_IMM:
			value = ea->imm;
			break;
		default:
			cpu->cycles += 4;
			if (size == 0) {
				value = md_read8(ea->addr);
			} else if (size == 1) {
				value = md_read16(ea->addr);
			} else {
				value = md_read32(ea->addr);
			}
			break;
	}

	return value & mask;
}

static void set_dreg(M68K* cpu, int reg, int size, uint32_t value) {
	switch (size) {
		case 0:
			cpu->d[reg] = (cpu->d[reg] & 0xFFFFFF00u) | (value & 0xFFu);
			break;
		case 1:
			cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | (value & 0xFFFFu);
			break;
		default:
			cpu->d[reg] = value;
			break;
	}
}

static void ea_write(M68K* cpu, const EA* ea, int size, uint32_t value) {
	switch (ea->kind) {
		case EA_DN:
			set_dreg(cpu, ea->reg, size, value);
			break;
		case EA_AN:
			cpu->a[ea->reg] = value;
			break;
		default:
			cpu->cycles += 4;
			if (size == 0) {
				md_write8(ea->addr, (uint8_t)value);
			} else if (size == 1) {
				md_write16(ea->addr, (uint16_t)value);
			} else {
				md_write32(ea->addr, value);
			}
			break;
	}
}

static uint32_t ea_control_address(const EA* ea) {
	if (ea->kind == EA_MEM) {
		return ea->addr;
	}
	if (ea->kind == EA_AN) {
		return ea->addr;
	}
	return ea->imm;
}

M68K_FAST_INLINE void set_nz(M68K* cpu, uint32_t value, int size) {
	uint32_t v = value & size_mask(size);
	uint32_t sr = cpu->sr & ~(FLAG_N | FLAG_Z);

	if ((v & size_sign(size)) != 0) {
		sr |= FLAG_N;
	}
	if (v == 0) {
		sr |= FLAG_Z;
	}
	cpu->sr = sr;
}

M68K_FAST_INLINE void set_logic_flags(M68K* cpu, uint32_t value, int size) {
	uint32_t v = value & size_mask(size);
	uint32_t sign = size_sign(size);
	uint32_t sr = cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C);

	sr |= ((uint32_t)0 - (uint32_t)((v & sign) != 0)) & FLAG_N;
	sr |= ((uint32_t)0 - (uint32_t)(v == 0)) & FLAG_Z;
	cpu->sr = sr;
}

static uint32_t add_flags(M68K* cpu, uint32_t a, uint32_t b, uint32_t carry, int size, int keep_z) {
	uint32_t mask = size_mask(size);
	uint32_t sign = size_sign(size);
	uint32_t res, sum;
	int cf, vf;
	int old_z = (cpu->sr & FLAG_Z) != 0;
	uint32_t sr;
	uint32_t rv;

	a &= mask;
	b &= mask;
	if (size == 2) {
		uint32_t t = a + b;
		cf = (t < a) ? 1 : 0;
		sum = t + carry;
		if (sum < t) {
			cf = 1;
		}
		res = sum;
	} else {
		sum = a + b + carry;
		cf = (sum > mask) ? 1 : 0;
		res = sum & mask;
	}
	vf = ((~(a ^ b) & (a ^ res) & sign) != 0);

	rv = res & mask;
	sr = cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C | FLAG_X);
	if ((rv & sign) != 0) {
		sr |= FLAG_N;
	}
	if (rv == 0) {
		if (!keep_z || old_z) {
			sr |= FLAG_Z;
		}
	}
	if (vf) {
		sr |= FLAG_V;
	}
	if (cf) {
		sr |= FLAG_C | FLAG_X;
	}
	cpu->sr = sr;
	return res;
}

static uint32_t sub_flags(M68K* cpu, uint32_t a, uint32_t b, uint32_t carry, int size, int keep_z) {
	uint32_t mask = size_mask(size);
	uint32_t sign = size_sign(size);
	uint32_t res;
	int cf, vf;
	int old_z = (cpu->sr & FLAG_Z) != 0;
	uint32_t sr;
	uint32_t rv;

	a &= mask;
	b &= mask;
	if (size == 2) {
		cf = (a < b) || ((carry != 0) && (a == b));
		res = a - b - carry;
	} else {
		uint32_t sub = b + carry;
		cf = (a < sub) ? 1 : 0;
		res = (a - sub) & mask;
	}
	vf = (((a ^ b) & (a ^ res) & sign) != 0);

	rv = res & mask;
	sr = cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C | FLAG_X);
	if ((rv & sign) != 0) {
		sr |= FLAG_N;
	}
	if (rv == 0) {
		if (!keep_z || old_z) {
			sr |= FLAG_Z;
		}
	}
	if (vf) {
		sr |= FLAG_V;
	}
	if (cf) {
		sr |= FLAG_C | FLAG_X;
	}
	cpu->sr = sr;
	return res;
}

M68K_FAST_INLINE void cmp_flags(M68K* cpu, uint32_t a, uint32_t b, int size) {
	uint32_t x = cpu->sr & FLAG_X;

	sub_flags(cpu, a, b, 0, size, 0);
	cpu->sr = (cpu->sr & ~FLAG_X) | x;
}

static inline int cond_true(M68K* cpu, int cc) {
	switch (cc & 0xF) {
		case 0:
			return 1;
		case 1:
			return 0;
		case 2:
			return !flag_get(cpu, FLAG_C) && !flag_get(cpu, FLAG_Z);
		case 3:
			return flag_get(cpu, FLAG_C) || flag_get(cpu, FLAG_Z);
		case 4:
			return !flag_get(cpu, FLAG_C);
		case 5:
			return flag_get(cpu, FLAG_C);
		case 6:
			return !flag_get(cpu, FLAG_Z);
		case 7:
			return flag_get(cpu, FLAG_Z);
		case 8:
			return !flag_get(cpu, FLAG_V);
		case 9:
			return flag_get(cpu, FLAG_V);
		case 10:
			return !flag_get(cpu, FLAG_N);
		case 11:
			return flag_get(cpu, FLAG_N);
		case 12:
			return flag_get(cpu, FLAG_N) == flag_get(cpu, FLAG_V);
		case 13:
			return flag_get(cpu, FLAG_N) != flag_get(cpu, FLAG_V);
		case 14:
			return !flag_get(cpu, FLAG_Z) && (flag_get(cpu, FLAG_N) == flag_get(cpu, FLAG_V));
		default:
			return flag_get(cpu, FLAG_Z) || (flag_get(cpu, FLAG_N) != flag_get(cpu, FLAG_V));
	}
}

M68K_FAST_INLINE int m68k_cond_fast(M68K* cpu, int cc) {
	return m68k_cond_lut[cc & 0xF][cpu->sr & 0x1Fu];
}

static inline void m68k_swap_stacks(M68K* cpu) {
	uint32_t sp = cpu->a[7];

	cpu->a[7] = cpu->usp;
	cpu->usp = sp;
}

M68K_FAST_INLINE void m68k_set_sr(M68K* cpu, uint32_t new_sr) {
	new_sr &= 0xA71Fu;
	if (((cpu->sr ^ new_sr) & SR_S) != 0) {
		m68k_swap_stacks(cpu);
	}
	cpu->sr = new_sr;
}

static inline void m68k_rte(M68K* cpu) {
	uint16_t new_sr = pop16(cpu);
	uint32_t new_pc = pop32(cpu);

	if (((cpu->sr ^ new_sr) & SR_S) != 0) {
		m68k_swap_stacks(cpu);
	}
	cpu->sr = (uint32_t)new_sr & 0xA71Fu;
	cpu->pc = new_pc;
}

static void m68k_exception(M68K* cpu, int vector) {
	uint32_t handler = md_read32((uint32_t)vector * 4);
	uint32_t old_sr = cpu->sr;

	if ((vector == 4) || (vector == 10) || (vector == 11) || (handler == 0) || (handler == 0xFFFFFFFFu)) {
		cpu->fault = 1;
		cpu->fault_vector = vector;
		cpu->fault_pc = (cpu->pc >= 2) ? (cpu->pc - 2) : cpu->pc;
		cpu->fault_opcode = md_read16(cpu->fault_pc);
		cpu->halted = 1;
		return;
	}

	if ((cpu->sr & SR_S) == 0) {
		m68k_swap_stacks(cpu);
	}
	cpu->sr |= SR_S;
	cpu->sr &= ~SR_T;
	push32(cpu, cpu->pc);
	push16(cpu, (uint16_t)old_sr);
	cpu->pc = handler;
}

static uint32_t do_shift(M68K* cpu, int type, int dir, int count, int size, uint32_t value) {
	uint32_t mask = size_mask(size);
	uint32_t sign = size_sign(size);
	int bits = 8 << size;
	int cf = 0;
	int vf = 0;
	int xf = flag_get(cpu, FLAG_X);
	uint32_t res = value & mask;

	if (type == 3) {
		count %= bits;
	} else if (type == 2) {
		count %= (bits + 1);
	}

	if (count == 0) {
		set_nz(cpu, res, size);
		flag_set(cpu, FLAG_V, 0);
		flag_set(cpu, FLAG_C, 0);
		return res;
	}

	for (int i = 0; i < count; i++) {
		if (dir) {
			if (type == 0) {
				int old_sign = (res & sign) != 0;
				cf = old_sign;
				xf = cf;
				res = (res << 1) & mask;
				if (((res & sign) != 0) != old_sign) {
					vf = 1;
				}
			} else if (type == 1) {
				cf = (res & sign) != 0;
				xf = cf;
				res = (res << 1) & mask;
			} else if (type == 2) {
				int old_sign = (res & sign) != 0;
				cf = old_sign;
				res = ((res << 1) & mask) | (xf ? 1 : 0);
				xf = cf;
			} else {
				int old_sign = (res & sign) != 0;
				cf = old_sign;
				res = ((res << 1) & mask) | (cf ? 1 : 0);
			}
		} else {
			if (type == 0) {
				int old_sign = (res & sign) != 0;
				cf = res & 1;
				xf = cf;
				res >>= 1;
				if (old_sign) {
					res |= sign;
				}
			} else if (type == 1) {
				cf = res & 1;
				xf = cf;
				res >>= 1;
			} else if (type == 2) {
				int in = xf;
				cf = res & 1;
				res >>= 1;
				if (in) {
					res |= sign;
				}
				xf = cf;
			} else {
				cf = res & 1;
				res >>= 1;
				if (cf) {
					res |= sign;
				}
			}
		}
	}

	res &= mask;
	set_nz(cpu, res, size);
	flag_set(cpu, FLAG_V, (type == 0) ? vf : 0);
	flag_set(cpu, FLAG_C, cf);
	if (type == 0 || type == 1 || type == 2) {
		flag_set(cpu, FLAG_X, xf);
	}
	return res;
}

static uint32_t bcd_add(M68K* cpu, uint32_t dst, uint32_t src, int keep_z) {
	int x = flag_get(cpu, FLAG_X) ? 1 : 0;
	int lo = (int)(dst & 0xF) + (int)(src & 0xF) + x;
	int hi = (int)((dst >> 4) & 0xF) + (int)((src >> 4) & 0xF);
	int carry = 0;
	int z = flag_get(cpu, FLAG_Z);
	uint8_t res;

	if (lo > 9) {
		lo += 6;
		hi++;
	}
	if (hi > 9) {
		hi += 6;
		carry = 1;
	}
	res = (uint8_t)(((hi & 0xF) << 4) | (lo & 0xF));
	flag_set(cpu, FLAG_C, carry);
	flag_set(cpu, FLAG_X, carry);
	if (keep_z && (res != 0)) {
		z = 0;
	} else {
		z = (res == 0);
	}
	flag_set(cpu, FLAG_Z, z);
	flag_set(cpu, FLAG_N, (res & 0x80) != 0);
	flag_set(cpu, FLAG_V, ((~(dst ^ src) & (dst ^ res) & 0x80) != 0));
	return res;
}

static uint32_t bcd_sub(M68K* cpu, uint32_t dst, uint32_t src, int keep_z) {
	int x = flag_get(cpu, FLAG_X) ? 1 : 0;
	int lo = (int)(dst & 0xF) - (int)(src & 0xF) - x;
	int hi = (int)((dst >> 4) & 0xF) - (int)((src >> 4) & 0xF);
	int borrow = 0;
	int z = flag_get(cpu, FLAG_Z);
	uint8_t res;

	if (lo < 0) {
		lo -= 6;
		hi--;
	}
	if (hi < 0) {
		hi -= 6;
		borrow = 1;
	}
	res = (uint8_t)(((hi & 0xF) << 4) | (lo & 0xF));
	flag_set(cpu, FLAG_C, borrow);
	flag_set(cpu, FLAG_X, borrow);
	if (keep_z && (res != 0)) {
		z = 0;
	} else {
		z = (res == 0);
	}
	flag_set(cpu, FLAG_Z, z);
	flag_set(cpu, FLAG_N, (res & 0x80) != 0);
	flag_set(cpu, FLAG_V, (((dst ^ src) & (dst ^ res) & 0x80) != 0));
	return res;
}

static void do_movem(M68K* cpu, uint16_t op) {
	int d = (op >> 10) & 1;
	int long_size = (op >> 6) & 1;
	int size = long_size ? 2 : 1;
	int step = size_step(size);
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	uint16_t mask = fetch16(cpu);
	int count = 0;

	for (int i = 0; i < 16; i++) {
		if (mask & (1u << i)) {
			count++;
		}
	}
	if (count == 0) {
		return;
	}

	if (!d) {
		uint32_t addr;
		if (mode == 4) {
			addr = cpu->a[reg];
			for (int bit = 0; bit < 16; bit++) {
				if (!(mask & (1u << bit))) {
					continue;
				}
				uint32_t val;
				if (bit < 8) {
					val = cpu->a[7 - bit];
				} else {
					val = cpu->d[15 - bit];
				}
				addr -= step;
				if (size == 0) {
					md_write8(addr, (uint8_t)val);
				} else if (size == 1) {
					md_write16(addr, (uint16_t)val);
				} else {
					md_write32(addr, val);
				}
			}
			cpu->a[reg] = addr;
		} else if (mode == 3) {
			addr = cpu->a[reg];
			for (int bit = 0; bit < 16; bit++) {
				if (!(mask & (1u << bit))) {
					continue;
				}
				uint32_t val = (bit < 8) ? cpu->d[bit] : cpu->a[bit - 8];
				if (size == 0) {
					md_write8(addr, (uint8_t)val);
				} else if (size == 1) {
					md_write16(addr, (uint16_t)val);
				} else {
					md_write32(addr, val);
				}
				addr += step;
			}
			cpu->a[reg] = addr;
		} else {
			EA ea = ea_parse(cpu, mode, reg, size);
			addr = ea.addr;
			for (int bit = 0; bit < 16; bit++) {
				if (!(mask & (1u << bit))) {
					continue;
				}
				uint32_t val = (bit < 8) ? cpu->d[bit] : cpu->a[bit - 8];
				if (size == 0) {
					md_write8(addr, (uint8_t)val);
				} else if (size == 1) {
					md_write16(addr, (uint16_t)val);
				} else {
					md_write32(addr, val);
				}
				addr += step;
			}
		}
	} else {
		uint32_t addr;
		if (mode == 3) {
			addr = cpu->a[reg];
		} else {
			EA ea = ea_parse(cpu, mode, reg, size);
			addr = ea.addr;
		}
		for (int bit = 0; bit < 16; bit++) {
			if (!(mask & (1u << bit))) {
				continue;
			}
			uint32_t val;
			if (size == 0) {
				val = md_read8(addr);
			} else if (size == 1) {
				val = (uint32_t)(int32_t)(int16_t)md_read16(addr);
			} else {
				val = md_read32(addr);
			}
			if (bit < 8) {
				set_dreg(cpu, bit, size, val);
			} else {
				cpu->a[bit - 8] = val;
			}
			addr += step;
		}
		if (mode == 3) {
			cpu->a[reg] = addr;
		}
	}
}

static void do_bit_op(M68K* cpu, uint16_t op, int dynamic) {
	int ea_mode = (op >> 3) & 7;
	int ea_reg = op & 7;
	int op_type = (op >> 6) & 3;
	uint32_t bit = dynamic ? cpu->d[(op >> 9) & 7] : fetch16(cpu);
	int is_dn = (ea_mode == 0);
	EA ea;
	uint32_t val;
	uint32_t bit_mask;
	int old_bit;

	if (is_dn) {
		bit &= 31;
		bit_mask = 1u << bit;
	} else {
		bit &= 7;
		bit_mask = 1u << bit;
	}

	ea = ea_parse(cpu, ea_mode, ea_reg, is_dn ? 2 : 0);
	val = ea_read(cpu, &ea, is_dn ? 2 : 0);
	old_bit = (val & bit_mask) != 0;
	flag_set(cpu, FLAG_Z, !old_bit);

	if (op_type == 1) {
		val ^= bit_mask;
	} else if (op_type == 2) {
		val &= ~bit_mask;
	} else if (op_type == 3) {
		val |= bit_mask;
	}

	if (op_type != 0) {
		ea_write(cpu, &ea, is_dn ? 2 : 0, val);
	}
}

static void do_movep(M68K* cpu, uint16_t op) {
	int dn = (op >> 9) & 7;
	int an = op & 7;
	int oo = (op >> 6) & 3;
	int32_t disp = (int16_t)fetch16(cpu);
	uint32_t addr = cpu->a[an] + disp;

	if (oo < 2) {
		if (oo == 0) {
			uint32_t v = ((uint32_t)md_read8(addr) << 8) | md_read8(addr + 2);
			cpu->d[dn] = (cpu->d[dn] & 0xFFFF0000u) | v;
		} else {
			uint32_t v = ((uint32_t)md_read8(addr) << 24) | ((uint32_t)md_read8(addr + 2) << 16) | ((uint32_t)md_read8(addr + 4) << 8) | md_read8(addr + 6);
			cpu->d[dn] = v;
		}
	} else {
		if (oo == 2) {
			md_write8(addr, (uint8_t)(cpu->d[dn] >> 8));
			md_write8(addr + 2, (uint8_t)cpu->d[dn]);
		} else {
			md_write8(addr, (uint8_t)(cpu->d[dn] >> 24));
			md_write8(addr + 2, (uint8_t)(cpu->d[dn] >> 16));
			md_write8(addr + 4, (uint8_t)(cpu->d[dn] >> 8));
			md_write8(addr + 6, (uint8_t)cpu->d[dn]);
		}
	}
}

static void do_lea(M68K* cpu, uint16_t op) {
	int an = (op >> 9) & 7;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	EA ea;

	if (mode == 1) {
		cpu->a[an] = cpu->a[reg];
		return;
	}
	ea = ea_parse(cpu, mode, reg, 2);
	cpu->a[an] = ea_control_address(&ea);
}

static void do_mulu(M68K* cpu, uint16_t op, int signed_mul) {
	int dn = (op >> 9) & 7;
	EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
	uint32_t src = ea_read(cpu, &ea, 1);
	uint32_t res;

	if (signed_mul) {
		res = (uint32_t)((int32_t)(int16_t)cpu->d[dn] * (int32_t)(int16_t)src);
	} else {
		res = (uint32_t)((uint32_t)(uint16_t)cpu->d[dn] * (uint32_t)(uint16_t)src);
	}

	cpu->d[dn] = res;
	set_nz(cpu, res, 2);
	flag_set(cpu, FLAG_V, 0);
	flag_set(cpu, FLAG_C, 0);
}

static void do_div(M68K* cpu, uint16_t op, int signed_div) {
	int dn = (op >> 9) & 7;
	EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
	uint32_t src = ea_read(cpu, &ea, 1);
	uint32_t dividend = cpu->d[dn];

	if (src == 0) {
		m68k_exception(cpu, 5);
		return;
	}

	if (!signed_div) {
		uint32_t quotient = dividend / src;
		uint32_t remainder = dividend % src;
		if (quotient > 0xFFFFu) {
			flag_set(cpu, FLAG_V, 1);
			flag_set(cpu, FLAG_C, 0);
			return;
		}
		cpu->d[dn] = (remainder << 16) | (quotient & 0xFFFFu);
		set_nz(cpu, quotient, 1);
		flag_set(cpu, FLAG_V, 0);
		flag_set(cpu, FLAG_C, 0);
	} else {
		int64_t a = (int64_t)(int32_t)dividend;
		int32_t b = (int32_t)(int16_t)src;
		int64_t q = a / b;
		int64_t r = a % b;
		if ((q > 32767) || (q < -32768)) {
			flag_set(cpu, FLAG_V, 1);
			flag_set(cpu, FLAG_C, 0);
			return;
		}
		cpu->d[dn] = ((uint32_t)(uint16_t)(int16_t)r << 16) | ((uint32_t)q & 0xFFFFu);
		set_nz(cpu, (uint32_t)q, 1);
		flag_set(cpu, FLAG_V, 0);
		flag_set(cpu, FLAG_C, 0);
	}
}

static void do_addx(M68K* cpu, uint16_t op, int subtract, int size) {
	int reg1 = (op >> 9) & 7;
	int reg2 = op & 7;
	int mode = (op >> 3) & 7;

	if (mode == 0) {
		uint32_t dst = cpu->d[reg1] & size_mask(size);
		uint32_t src = cpu->d[reg2] & size_mask(size);
		uint32_t res = subtract ? sub_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1) : add_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1);
		set_dreg(cpu, reg1, size, res);
	} else {
		int step = size_step(size);
		uint32_t sa, da, src, dst, res;

		cpu->a[reg2] -= step;
		cpu->a[reg1] -= step;
		sa = cpu->a[reg2];
		da = cpu->a[reg1];
		if (size == 0) {
			src = md_read8(sa);
			dst = md_read8(da);
		} else if (size == 1) {
			src = md_read16(sa);
			dst = md_read16(da);
		} else {
			src = md_read32(sa);
			dst = md_read32(da);
		}
		res = subtract ? sub_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1) : add_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1);
		if (size == 0) {
			md_write8(da, (uint8_t)res);
		} else if (size == 1) {
			md_write16(da, (uint16_t)res);
		} else {
			md_write32(da, res);
		}
	}
}

static void do_bcd_mem(M68K* cpu, uint16_t op, int add) {
	int reg1 = (op >> 9) & 7;
	int reg2 = op & 7;
	uint32_t a, b;

	if ((op & 0x38) == 0) {
		a = cpu->d[reg1] & 0xFF;
		b = cpu->d[reg2] & 0xFF;
		set_dreg(cpu, reg1, 0, add ? bcd_add(cpu, a, b, 1) : bcd_sub(cpu, a, b, 1));
	} else {
		cpu->a[reg2] -= 1;
		cpu->a[reg1] -= 1;
		a = md_read8(cpu->a[reg1]);
		b = md_read8(cpu->a[reg2]);
		md_write8(cpu->a[reg1], (uint8_t)(add ? bcd_add(cpu, a, b, 1) : bcd_sub(cpu, a, b, 1)));
	}
}

static void do_scc(M68K* cpu, uint16_t op) {
	int cc = (op >> 8) & 0xF;
	EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 0);
	ea_write(cpu, &ea, 0, cond_true(cpu, cc) ? 0xFF : 0x00);
}

static inline void do_dbcc(M68K* cpu, uint16_t op) {
	int cc = (op >> 8) & 0xF;
	int reg = op & 7;
	uint32_t base = cpu->pc;
	int16_t disp = (int16_t)fetch16(cpu);

	if (!cond_true(cpu, cc)) {
		uint16_t val = (uint16_t)((cpu->d[reg] & 0xFFFFu) - 1);
		cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | val;
		if (val != 0xFFFFu) {
			cpu->pc = base + disp;
		}
	}
}

static void exec_op(M68K* cpu, uint16_t op, uint32_t op_pc) {
	int line = (op >> 12) & 0xF;

	switch (line) {
		case 0x0: {
			int group = (op >> 9) & 7;
			int size = (op >> 6) & 3;

			if (op & 0x0100) {
				if ((op & 0x0038) == 0x0008) {
					do_movep(cpu, op);
				} else {
					do_bit_op(cpu, op, 1);
				}
			} else if ((op & 0xFE00) == 0x0800) {
				do_bit_op(cpu, op, 0);
			} else if ((group == 0) || (group == 1) || (group == 2) || (group == 3) || (group == 5) || (group == 6)) {
				if (((op & 0x003F) == 0x003C) && ((group == 0) || (group == 1) || (group == 5))) {
					uint32_t imm = fetch16(cpu);
					if (size == 0) {
						imm &= 0xFFu;
						if (group == 0) {
							cpu->sr = (cpu->sr & ~0x001Fu) | ((cpu->sr | imm) & 0x001Fu);
						} else if (group == 1) {
							cpu->sr = (cpu->sr & ~0x001Fu) | (cpu->sr & imm & 0x001Fu);
						} else {
							cpu->sr = (cpu->sr & ~0x001Fu) | ((cpu->sr ^ imm) & 0x001Fu);
						}
					} else {
						uint32_t new_sr;

						if (group == 0) {
							new_sr = cpu->sr | imm;
						} else if (group == 1) {
							new_sr = cpu->sr & imm;
						} else {
							new_sr = cpu->sr ^ imm;
						}
						m68k_set_sr(cpu, new_sr);
					}
				} else {
					uint32_t imm;
					EA ea;
					uint32_t dst;
					int dst_size = size;

					if (dst_size == 3) {
						dst_size = 2;
					}

					if (dst_size == 0) {
						imm = fetch16(cpu) & 0xFF;
					} else if (dst_size == 1) {
						imm = fetch16(cpu);
					} else {
						imm = fetch32(cpu);
					}

					if (((op >> 3) & 7) == 0) {
						int dn = op & 7;
						uint32_t res;

						dst = cpu->d[dn] & size_mask(dst_size);
						if (group == 0) {
							res = dst | imm;
							set_dreg(cpu, dn, dst_size, res);
							set_logic_flags(cpu, res, dst_size);
						} else if (group == 1) {
							res = dst & imm;
							set_dreg(cpu, dn, dst_size, res);
							set_logic_flags(cpu, res, dst_size);
						} else if (group == 2) {
							res = sub_flags(cpu, dst, imm, 0, dst_size, 0);
							set_dreg(cpu, dn, dst_size, res);
						} else if (group == 3) {
							res = add_flags(cpu, dst, imm, 0, dst_size, 0);
							set_dreg(cpu, dn, dst_size, res);
						} else if (group == 5) {
							res = dst ^ imm;
							set_dreg(cpu, dn, dst_size, res);
							set_logic_flags(cpu, res, dst_size);
						} else {
							cmp_flags(cpu, dst, imm, dst_size);
						}
					} else {
						ea = ea_parse(cpu, (op >> 3) & 7, op & 7, dst_size);
						dst = ea_read(cpu, &ea, dst_size);

						switch (group) {
							case 0: {
								uint32_t res = dst | imm;
								ea_write(cpu, &ea, dst_size, res);
								set_logic_flags(cpu, res, dst_size);
								break;
							}
							case 1: {
								uint32_t res = dst & imm;
								ea_write(cpu, &ea, dst_size, res);
								set_logic_flags(cpu, res, dst_size);
								break;
							}
							case 2: {
								uint32_t res = sub_flags(cpu, dst, imm, 0, dst_size, 0);
								ea_write(cpu, &ea, dst_size, res);
								break;
							}
							case 3: {
								uint32_t res = add_flags(cpu, dst, imm, 0, dst_size, 0);
								ea_write(cpu, &ea, dst_size, res);
								break;
							}
							case 5: {
								uint32_t res = dst ^ imm;
								ea_write(cpu, &ea, dst_size, res);
								set_logic_flags(cpu, res, dst_size);
								break;
							}
							case 6:
								cmp_flags(cpu, dst, imm, dst_size);
								break;
							default:
								break;
						}
					}
				}
			} else {
				m68k_exception(cpu, 4);
			}
			break;
		}

		case 0x1:
		case 0x2:
		case 0x3: {
			int size;
			int src_mode = (op >> 3) & 7;
			int src_reg = op & 7;
			int dst_mode = (op >> 6) & 7;
			int dst_reg = (op >> 9) & 7;
			EA src, dst;
			uint32_t val;

			if (line == 1) {
				size = 0;
			} else if (line == 2) {
				size = 2;
			} else {
				size = 1;
			}

			src = ea_parse(cpu, src_mode, src_reg, size);
			val = ea_read(cpu, &src, size);

			if (dst_mode == 1) {
				if (size == 0) {
					m68k_exception(cpu, 4);
					break;
				}
				if (size == 1) {
					cpu->a[dst_reg] = (uint32_t)(int32_t)(int16_t)val;
				} else {
					cpu->a[dst_reg] = val;
				}
			} else {
				dst = ea_parse(cpu, dst_mode, dst_reg, size);
				ea_write(cpu, &dst, size, val);
				set_logic_flags(cpu, val, size);
			}
			break;
		}

		case 0x4: {
			if ((op & 0xFF00) == 0x4A00) {
				int size = (op >> 6) & 3;
				int mode = (op >> 3) & 7;
				int reg = op & 7;
				if (size < 3) {
					uint32_t val;

					if ((mode == 7) && (reg == 1)) {
						uint32_t addr = fetch32(cpu);
						cpu->cycles += 4;
						if (size == 0) {
							val = md_read8(addr);
						} else if (size == 1) {
							val = md_read16(addr);
						} else {
							val = md_read32(addr);
						}
					} else {
						EA ea = ea_parse(cpu, mode, reg, size);
						val = ea_read(cpu, &ea, size);
					}
					set_nz(cpu, val, size);
					flag_set(cpu, FLAG_V, 0);
					flag_set(cpu, FLAG_C, 0);
				} else {
					m68k_exception(cpu, 4);
				}
				break;
			}
			if (op == 0x4E75) {
				cpu->pc = pop32(cpu);
				break;
			}
			if (op == 0x4E71) {
				break;
			}
			if (op == 0x4E73) {
				m68k_rte(cpu);
				break;
			}
			if (op == 0x4EB9) {
				uint32_t target = fetch32(cpu);
				push32(cpu, cpu->pc);
				cpu->pc = target;
				break;
			}
			if (op == 0x4EBA) {
				uint32_t base = cpu->pc;
				int16_t disp = (int16_t)fetch16(cpu);
				push32(cpu, cpu->pc);
				cpu->pc = base + (int32_t)disp;
				break;
			}
			if ((op & 0xFF00) == 0x4E00) {
				if ((op & 0xFFC0) == 0x4E80) {
					EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 2);
					uint32_t target = ea_control_address(&ea);
					push32(cpu, cpu->pc);
					cpu->pc = target;
				} else if ((op & 0xFFC0) == 0x4EC0) {
					EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 2);
					cpu->pc = ea_control_address(&ea);
				} else if ((op & 0xFFF0) == 0x4E40) {
					m68k_exception(cpu, 32 + (op & 0xF));
				} else if ((op & 0xFFF8) == 0x4E50) {
					int an = op & 7;
					int16_t disp = (int16_t)fetch16(cpu);
					push32(cpu, cpu->a[an]);
					cpu->a[an] = cpu->a[7];
					cpu->a[7] += disp;
				} else if ((op & 0xFFF8) == 0x4E58) {
					int an = op & 7;
					cpu->a[7] = cpu->a[an];
					cpu->a[an] = pop32(cpu);
				} else if ((op & 0xFFF8) == 0x4E60) {
					cpu->usp = cpu->a[op & 7];
				} else if ((op & 0xFFF8) == 0x4E68) {
					cpu->a[op & 7] = cpu->usp;
				} else {
					switch (op) {
						case 0x4E70:
							break;
						case 0x4E71:
							break;
						case 0x4E72: {
							m68k_set_sr(cpu, fetch16(cpu));
							cpu->stopped = 1;
							break;
						}
						case 0x4E73: {
							m68k_rte(cpu);
							break;
						}
						case 0x4E75:
							cpu->pc = pop32(cpu);
							break;
						case 0x4E76:
							if (flag_get(cpu, FLAG_V)) {
								m68k_exception(cpu, 7);
							}
							break;
						case 0x4E77:
							cpu->sr = (cpu->sr & 0xFF00u) | (pop16(cpu) & 0x00FFu);
							cpu->pc = pop32(cpu);
							break;
						default:
							m68k_exception(cpu, 4);
							break;
					}
				}
			} else if ((op & 0xF1C0) == 0x41C0) {
				do_lea(cpu, op);
			} else if ((op & 0xF1C0) == 0x4180) {
				int dn = (op >> 9) & 7;
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
				int16_t bound = (int16_t)ea_read(cpu, &ea, 1);
				int16_t regv = (int16_t)cpu->d[dn];
				if (regv < 0) {
					flag_set(cpu, FLAG_N, 1);
					m68k_exception(cpu, 6);
				} else if (regv > bound) {
					flag_set(cpu, FLAG_N, 0);
					m68k_exception(cpu, 6);
				}
			} else if ((op & 0xF900) == 0x4000) {
				int opk = (op >> 9) & 3;
				int size = (op >> 6) & 3;

				if (size == 3) {
					if (opk == 0) {
						EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
						ea_write(cpu, &ea, 1, cpu->sr);
					} else if (opk == 1) {
						EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
						ea_write(cpu, &ea, 1, cpu->sr & 0x001Fu);
					} else if (opk == 2) {
						EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
						uint16_t v = (uint16_t)ea_read(cpu, &ea, 1);
						cpu->sr = (cpu->sr & 0xFF00u) | (v & 0x001Fu);
					} else {
						EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
						m68k_set_sr(cpu, (uint16_t)ea_read(cpu, &ea, 1));
					}
				} else {
					EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
					uint32_t val = ea_read(cpu, &ea, size);
					uint32_t res;

					if (opk == 0) {
						res = sub_flags(cpu, 0, val, flag_get(cpu, FLAG_X), size, 1);
						ea_write(cpu, &ea, size, res);
					} else if (opk == 1) {
						ea_write(cpu, &ea, size, 0);
						flag_set(cpu, FLAG_N, 0);
						flag_set(cpu, FLAG_Z, 1);
						flag_set(cpu, FLAG_V, 0);
						flag_set(cpu, FLAG_C, 0);
					} else if (opk == 2) {
						res = sub_flags(cpu, 0, val, 0, size, 0);
						ea_write(cpu, &ea, size, res);
					} else {
						res = (~val) & size_mask(size);
						ea_write(cpu, &ea, size, res);
						set_logic_flags(cpu, res, size);
					}
				}
			} else if ((op & 0xFFC0) == 0x4800) {
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 0);
				uint32_t val = ea_read(cpu, &ea, 0);
				uint32_t res = bcd_sub(cpu, 0, val, 1);
				ea_write(cpu, &ea, 0, res);
			} else if ((op & 0xFFC0) == 0x4840) {
				int mode = (op >> 3) & 7;
				int reg = op & 7;
				if (mode == 0) {
					uint32_t v = cpu->d[reg];
					cpu->d[reg] = (v >> 16) | (v << 16);
					set_logic_flags(cpu, cpu->d[reg], 2);
				} else {
					EA ea = ea_parse(cpu, mode, reg, 2);
					uint32_t addr = ea_control_address(&ea);
					push32(cpu, addr);
				}
			} else if ((op & 0xFFF8) == 0x4880) {
				int reg = op & 7;
				uint32_t v = (uint32_t)(int32_t)(int8_t)cpu->d[reg];
				set_dreg(cpu, reg, 1, v);
				set_logic_flags(cpu, v, 1);
			} else if ((op & 0xFFF8) == 0x48C0) {
				int reg = op & 7;
				uint32_t v = (uint32_t)(int32_t)(int16_t)cpu->d[reg];
				set_dreg(cpu, reg, 2, v);
				set_logic_flags(cpu, v, 2);
			} else if ((op & 0xFB80) == 0x4880) {
				do_movem(cpu, op);
			} else if (op == 0x4AFC) {
				m68k_exception(cpu, 4);
			} else if ((op & 0xFFC0) == 0x4AC0) {
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 0);
				uint32_t val = ea_read(cpu, &ea, 0);
				val |= 0x80;
				ea_write(cpu, &ea, 0, val);
				set_logic_flags(cpu, val, 0);
			} else {
				m68k_exception(cpu, 4);
			}
			break;
		}

		case 0x5: {
			int size = (op >> 6) & 3;
			if (size == 3) {
				int mode = (op >> 3) & 7;
				if (mode == 1) {
					do_dbcc(cpu, op);
				} else {
					do_scc(cpu, op);
				}
			} else {
				int data = (op >> 9) & 7;
				int sub = (op >> 8) & 1;
				int mode = (op >> 3) & 7;
				int reg = op & 7;
				EA ea;

				if (data == 0) {
					data = 8;
				}

				if (mode == 1) {
					if (sub) {
						cpu->a[reg] -= data;
					} else {
						cpu->a[reg] += data;
					}
				} else {
					uint32_t val, res;
					ea = ea_parse(cpu, mode, reg, size);
					val = ea_read(cpu, &ea, size);
					res = sub ? sub_flags(cpu, val, (uint32_t)data, 0, size, 0) : add_flags(cpu, val, (uint32_t)data, 0, size, 0);
					ea_write(cpu, &ea, size, res);
				}
			}
			break;
		}

		case 0x6: {
			int cc = (op >> 8) & 0xF;
			uint8_t disp8 = (uint8_t)(op & 0xFF);
			uint32_t base = cpu->pc;
			int32_t disp;
			uint32_t ret_pc;

			if ((cc != 1) && (disp8 != 0)) {
				if ((cc == 0) || cond_true(cpu, cc)) {
					cpu->pc += (int32_t)(int8_t)disp8;
				}
				break;
			}

			if (cc == 1) {
				if (disp8 == 0) {
					disp = (int16_t)fetch16(cpu);
					ret_pc = cpu->pc;
				} else {
					disp = (int8_t)disp8;
					ret_pc = base;
				}
				push32(cpu, ret_pc);
				cpu->pc = base + (uint32_t)disp;
			} else {
				if (disp8 == 0) {
					disp = (int16_t)fetch16(cpu);
				} else {
					disp = (int8_t)disp8;
				}
				if ((cc == 0) || cond_true(cpu, cc)) {
					cpu->pc = base + (uint32_t)disp;
				}
			}
			break;
		}

		case 0x7: {
			if (op & 0x0100) {
				m68k_exception(cpu, 4);
			} else {
				int reg = (op >> 9) & 7;
				uint32_t val = (uint32_t)(int32_t)(int8_t)(op & 0xFF);
				cpu->d[reg] = val;
				set_logic_flags(cpu, val, 2);
			}
			break;
		}

		case 0x8:
		case 0xC: {
			int reg = (op >> 9) & 7;
			int opmode = (op >> 6) & 7;
			int is_and = (line == 0xC);

			if (is_and) {
				if ((op & 0xF1F8) == 0xC140) {
					int rx = (op >> 9) & 7;
					int ry = op & 7;
					uint32_t t = cpu->d[rx];
					cpu->d[rx] = cpu->d[ry];
					cpu->d[ry] = t;
					break;
				}
				if ((op & 0xF1F8) == 0xC148) {
					int rx = (op >> 9) & 7;
					int ry = op & 7;
					uint32_t t = cpu->a[rx];
					cpu->a[rx] = cpu->a[ry];
					cpu->a[ry] = t;
					break;
				}
				if ((op & 0xF1F8) == 0xC188) {
					int rx = (op >> 9) & 7;
					int ry = op & 7;
					uint32_t t = cpu->d[rx];
					cpu->d[rx] = cpu->a[ry];
					cpu->a[ry] = t;
					break;
				}
			}

			if (opmode == 3) {
				if (is_and) {
					do_mulu(cpu, op, 0);
				} else {
					do_div(cpu, op, 0);
				}
			} else if (opmode == 7) {
				if (is_and) {
					do_mulu(cpu, op, 1);
				} else {
					do_div(cpu, op, 1);
				}
			} else if ((opmode == 4) && (((op >> 3) & 7) <= 1)) {
				do_bcd_mem(cpu, op, is_and ? 1 : 0);
			} else if (opmode < 4) {
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, opmode);
				uint32_t src = ea_read(cpu, &ea, opmode);
				uint32_t dst = cpu->d[reg] & size_mask(opmode);
				uint32_t res = is_and ? (dst & src) : (dst | src);
				set_dreg(cpu, reg, opmode, res);
				set_logic_flags(cpu, res, opmode);
			} else {
				int size = opmode - 4;
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
				uint32_t src = cpu->d[reg] & size_mask(size);
				uint32_t dst = ea_read(cpu, &ea, size);
				uint32_t res = is_and ? (dst & src) : (dst | src);
				ea_write(cpu, &ea, size, res);
				set_logic_flags(cpu, res, size);
			}
			break;
		}

		case 0x9:
		case 0xD: {
			int reg = (op >> 9) & 7;
			int opmode = (op >> 6) & 7;
			int is_sub = (line == 0x9);

			if ((opmode == 3) || (opmode == 7)) {
				int size = (opmode == 3) ? 1 : 2;
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
				uint32_t src = ea_read(cpu, &ea, size);
				if (size == 1) {
					src = (uint32_t)(int32_t)(int16_t)src;
				}
				if (is_sub) {
					cpu->a[reg] -= src;
				} else {
					cpu->a[reg] += src;
				}
			} else if (opmode < 4) {
				int size = opmode;
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
				uint32_t src = ea_read(cpu, &ea, size);
				uint32_t dst = cpu->d[reg] & size_mask(size);
				uint32_t res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
				set_dreg(cpu, reg, size, res);
			} else {
				int size = opmode - 4;
				int mode = (op >> 3) & 7;
				if ((mode == 0) || (mode == 1)) {
					do_addx(cpu, op, is_sub, size);
				} else {
					EA ea = ea_parse(cpu, mode, op & 7, size);
					uint32_t src = cpu->d[reg] & size_mask(size);
					uint32_t dst = ea_read(cpu, &ea, size);
					uint32_t res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
					ea_write(cpu, &ea, size, res);
				}
			}
			break;
		}

		case 0xB: {
			int reg = (op >> 9) & 7;
			int opmode = (op >> 6) & 7;

			if ((opmode == 3) || (opmode == 7)) {
				int size = (opmode == 3) ? 1 : 2;
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
				uint32_t src = ea_read(cpu, &ea, size);
				if (size == 1) {
					src = (uint32_t)(int32_t)(int16_t)src;
				}
				cmp_flags(cpu, cpu->a[reg], src, 2);
			} else if (opmode < 4) {
				int size = opmode;
				EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
				uint32_t src = ea_read(cpu, &ea, size);
				uint32_t dst = cpu->d[reg] & size_mask(size);
				cmp_flags(cpu, dst, src, size);
			} else {
				int size = opmode - 4;
				int mode = (op >> 3) & 7;
				if (mode == 1) {
					int ay = reg;
					int ax = op & 7;
					uint32_t src, dst;
					cpu->a[ay] += size_step(size);
					cpu->a[ax] += size_step(size);
					if (size == 0) {
						src = md_read8(cpu->a[ay] - 1);
						dst = md_read8(cpu->a[ax] - 1);
					} else if (size == 1) {
						src = md_read16(cpu->a[ay] - 2);
						dst = md_read16(cpu->a[ax] - 2);
					} else {
						src = md_read32(cpu->a[ay] - 4);
						dst = md_read32(cpu->a[ax] - 4);
					}
					cmp_flags(cpu, dst, src, size);
				} else {
					EA ea = ea_parse(cpu, mode, op & 7, size);
					uint32_t src = cpu->d[reg] & size_mask(size);
					uint32_t dst = ea_read(cpu, &ea, size);
					uint32_t res = dst ^ src;
					ea_write(cpu, &ea, size, res);
					set_logic_flags(cpu, res, size);
				}
			}
			break;
		}

		case 0xE: {
			if ((op & 0x00C0) == 0x00C0) {
				if (op & 0x0800) {
					m68k_exception(cpu, 4);
				} else {
					int type = (op >> 9) & 3;
					int dir = (op >> 8) & 1;
					int mode = (op >> 3) & 7;
					int reg = op & 7;

					if ((type == 3) && (mode == 7) && (reg == 1)) {
						uint32_t addr = fetch32(cpu);
						uint16_t val, res;
						int cf;

						cpu->cycles += 4;
						val = md_read16(addr);
						if (dir) {
							cf = (val >> 15) & 1;
							res = (uint16_t)((val << 1) | cf);
						} else {
							cf = val & 1;
							res = (uint16_t)((val >> 1) | (cf << 15));
						}
						cpu->cycles += 4;
						md_write16(addr, res);
						set_nz(cpu, res, 1);
						flag_set(cpu, FLAG_V, 0);
						flag_set(cpu, FLAG_C, cf);
					} else {
						EA ea = ea_parse(cpu, mode, reg, 1);
						uint32_t val = ea_read(cpu, &ea, 1);
						uint32_t res = do_shift(cpu, type, dir, 1, 1, val);
						ea_write(cpu, &ea, 1, res);
					}
				}
			} else {
				int count_field = (op >> 9) & 7;
				int dir = (op >> 8) & 1;
				int size = (op >> 6) & 3;
				int reg_count = (op >> 5) & 1;
				int type = (op >> 3) & 3;
				int reg = op & 7;
				int count = reg_count ? (cpu->d[count_field] & 0x3F) : (count_field ? count_field : 8);
				uint32_t val = cpu->d[reg] & size_mask(size);
				uint32_t res = do_shift(cpu, type, dir, count, size, val);
				set_dreg(cpu, reg, size, res);
			}
			break;
		}

		default:
			m68k_exception(cpu, (line == 0xA) ? 10 : 11);
			break;
	}

	(void)op_pc;
}

static void m68k_find_hot_patterns(void) {
	m68k_fill_loop_pc = 0;
	m68k_test_loop_count = 0;
	m68k_trap4_handler_pc = 0;
	m68k_trap4_handler_next_pc = 0;
	if ((g_cps1.main_rom == NULL) || (g_cps1.main_rom_size < 64u)) {
		return;
	}
	{
		const uint16_t* w = (const uint16_t*)(const void*)g_cps1.main_rom;
		uint32_t words = g_cps1.main_rom_size >> 1;

		for (uint32_t i = 0; (i + 15u) < words; i++) {
			uint16_t v = w[i];

			if ((v == 0x30C0u) && (m68k_fill_loop_pc == 0u) && (w[i + 1u] == 0x30C1u) && (w[i + 2u] == 0xB1C9u) && (w[i + 3u] == 0x6DF8u)) {
				m68k_fill_loop_pc = i * 2u;

			} else if ((v == 0x2410u) && (m68k_test_loop_count < 4) && (w[i + 1u] == 0x3080u) && (w[i + 2u] == 0x3140u) && (w[i + 3u] == 0x0002u) && (w[i + 4u] == 0xB090u) && (w[i + 5u] == 0x6600u) && (w[i + 7u] == 0x20C2u) && (w[i + 8u] == 0xB3C8u) && (w[i + 9u] == 0x66ECu)) {
				m68k_test_loop_pcs[m68k_test_loop_count++] = i * 2u;
			} else if ((v == 0x206Du) && (m68k_trap4_handler_pc == 0u) && (w[i + 1u] == 0x8158u) && (w[i + 2u] == 0x117Cu) && (w[i + 3u] == 0x0004u) && (w[i + 4u] == 0x0000u) && (w[i + 5u] == 0x4E69u) && (w[i + 6u] == 0x2149u) && (w[i + 7u] == 0x0008u) && (w[i + 8u] == 0x315Fu) && (w[i + 9u] == 0x0002u) && (w[i + 10u] == 0x215Fu) && (w[i + 11u] == 0x0004u) && (w[i + 12u] == 0x6000u)) {
				uint32_t pc = i * 2u;

				m68k_trap4_handler_pc = pc;
				m68k_trap4_handler_next_pc = pc + 26u + (uint32_t)(int32_t)(int16_t)w[i + 13u];
			}
			if ((m68k_fill_loop_pc != 0u) && (m68k_test_loop_count >= 2) && (m68k_trap4_handler_pc != 0u)) {
				break;
			}
		}
		if ((m68k_trap4_handler_pc != 0u) && (md_read32(36u * 4u) != m68k_trap4_handler_pc)) {
			m68k_trap4_handler_pc = 0;
			m68k_trap4_handler_next_pc = 0;
		}
	}
}

static M68K_NOINLINE int m68k_fast_fill_loop(M68K* cpu, int max_cycles) {
	uint32_t pc = cpu->pc;
	uint32_t a0 = cpu->a[0];
	uint32_t a1 = cpu->a[1];
	int region;
	uint32_t diff;
	uint32_t iters;
	int budget;
	int n;
	uint16_t v0;
	uint16_t v1;

	if ((a1 <= a0) || ((a0 & 1u) != 0u) || ((a1 & 1u) != 0u)) {
		return 0;
	}
	if ((a0 >= 0x900000u) && (a1 <= 0x930000u)) {
		region = 1;

	} else if ((a0 >= 0xFF0000u) && (a1 <= 0x1000000u)) {
		region = 2;

	} else {
		return 0;
	}
	diff = a1 - a0;
	iters = (diff + 3u) >> 2;
	if (iters > 0x40000u) {
		return 0;
	}
	if (region == 1) {
		if ((a0 - 0x900000u) + iters * 4u > 0x30000u) {
			return 0;
		}

	} else if (((a0 - 0xFF0000u) + iters * 4u) > 0x10000u) {
		return 0;
	}
	budget = max_cycles - cpu->cycles;
	if (budget < 40) {
		return 0;
	}
	n = budget / 40;
	if ((uint32_t)n > iters) {
		n = (int)iters;
	}
	if (n <= 0) {
		return 0;
	}
	v0 = (uint16_t)cpu->d[0];
	v1 = (uint16_t)cpu->d[1];
	if (region == 1) {
		uint32_t index = (a0 - 0x900000u) >> 1;
		uint16_t* dst = &g_cps1.gfxram[index];

		if ((((uintptr_t)dst) & 3u) == 0u) {
			uint32_t pair = (uint32_t)v0 | ((uint32_t)v1 << 16);
			uint32_t* d32 = (uint32_t*)(void*)dst;

			for (int k = 0; k < n; k++) {
				d32[k] = pair;
			}

		} else {
			for (int k = 0; k < n; k++) {
				dst[k * 2] = v0;
				dst[k * 2 + 1] = v1;
			}
		}

	} else {
		uint16_t* dst = (uint16_t*)(void*)(g_cps1.workram + (a0 - 0xFF0000u));

		if ((((uintptr_t)dst) & 3u) == 0u) {
			uint32_t pair = (uint32_t)v0 | ((uint32_t)v1 << 16);
			uint32_t* d32 = (uint32_t*)(void*)dst;

			for (int k = 0; k < n; k++) {
				d32[k] = pair;
			}

		} else {
			for (int k = 0; k < n; k++) {
				dst[k * 2] = v0;
				dst[k * 2 + 1] = v1;
			}
		}
	}
	cpu->a[0] = a0 + (uint32_t)n * 4u;
	cpu->cycles += n * 40;
	cmp_flags(cpu, cpu->a[0], a1, 2);
	if ((int32_t)(cpu->a[0] - a1) >= 0) {
		cpu->pc = pc + 8u;
	}
	return 1;
}

static M68K_NOINLINE int m68k_fast_test_loop(M68K* cpu, int max_cycles) {
	uint32_t pc = cpu->pc;
	uint32_t a0 = cpu->a[0];
	uint32_t a1 = cpu->a[1];
	uint32_t d0 = cpu->d[0];
	uint32_t diff;
	uint32_t iters;
	int budget;
	int n;

	if ((a1 <= a0) || ((diff = a1 - a0) & 3u) != 0u) {
		return 0;
	}
	if ((d0 & 0xFFFFu) != (d0 >> 16)) {
		return 0;
	}
	if ((a0 >= 0x900000u) && (a1 <= 0x930000u)) {
		;

	} else if ((a0 >= 0xFF0000u) && (a1 <= 0x1000000u)) {
		;

	} else {
		return 0;
	}
	iters = diff >> 2;
	budget = max_cycles - cpu->cycles;
	if (budget < 92) {
		return 0;
	}
	n = budget / 92;
	if ((uint32_t)n > iters) {
		n = (int)iters;
	}
	if (n <= 0) {
		return 0;
	}
	cpu->a[0] = a0 + (uint32_t)n * 4u;
	cpu->d[2] = md_read32(cpu->a[0] - 4u);
	cpu->cycles += n * 92;
	cmp_flags(cpu, a1, cpu->a[0], 2);
	if (cpu->a[0] == a1) {
		cpu->pc = pc + 20u;
	}
	return 1;
}

static M68K_NOINLINE void m68k_fast_trap4_handler(M68K* cpu) {
	uint32_t a0 = md_read32(cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8158);
	uint32_t a1;
	uint32_t sr_val;
	uint32_t pc_val;

	md_write8(a0, 4);
	a1 = cpu->usp;
	md_write32(a0 + 8u, a1);
	sr_val = pop16(cpu);
	md_write16(a0 + 2u, (uint16_t)sr_val);
	pc_val = pop32(cpu);
	md_write32(a0 + 4u, pc_val);
	cpu->a[0] = a0;
	cpu->a[1] = a1;
	set_logic_flags(cpu, pc_val, 2);
	cpu->pc = m68k_trap4_handler_next_pc;
	cpu->cycles += 108;
}

void cps1_m68k_reset(void) {
	M68K* cpu = &g_cps1.cpu;
	static int cond_ready;

	m68k_fast_rom = g_cps1.main_rom;
	m68k_fast_rom_limit = ((g_cps1.main_rom != NULL) && (g_cps1.main_rom_size > 1u)) ? (g_cps1.main_rom_size - 1u) : 0u;
	m68k_find_hot_patterns();

	if (!cond_ready) {
		for (int cc = 0; cc < 16; cc++) {
			for (int f = 0; f < 32; f++) {
				int c = (f & FLAG_C) != 0;
				int v = (f & FLAG_V) != 0;
				int z = (f & FLAG_Z) != 0;
				int n = (f & FLAG_N) != 0;
				int result = 0;

				switch (cc) {
					case 0:
						result = 1;
						break;
					case 1:
						result = 0;
						break;
					case 2:
						result = !c && !z;
						break;
					case 3:
						result = c || z;
						break;
					case 4:
						result = !c;
						break;
					case 5:
						result = c;
						break;
					case 6:
						result = !z;
						break;
					case 7:
						result = z;
						break;
					case 8:
						result = !v;
						break;
					case 9:
						result = v;
						break;
					case 10:
						result = !n;
						break;
					case 11:
						result = n;
						break;
					case 12:
						result = (n == v);
						break;
					case 13:
						result = (n != v);
						break;
					case 14:
						result = !z && (n == v);
						break;
					default:
						result = z || (n != v);
						break;
				}
				m68k_cond_lut[cc][f] = (uint8_t)result;
			}
		}
		for (int i = 0; i < 256; i++) {
			m68k_tst_flags8[i] = (uint8_t)(((i & 0x80) ? FLAG_N : 0) | ((i == 0) ? FLAG_Z : 0));
		}
		cond_ready = 1;
	}
	m68k_sched_loop_pc = 0;
	for (int i = 0; i < 8; i++) {
		cpu->d[i] = 0;
		cpu->a[i] = 0;
	}
	cpu->usp = 0;
	cpu->sr = 0x2700;
	cpu->a[7] = md_read32(0);
	cpu->pc = md_read32(4);
	cpu->stopped = 0;
	cpu->pending_irq = 0;
	cpu->cycles = 0;
	cpu->halted = 0;
	cpu->fault = 0;
	cpu->fault_vector = 0;
	cpu->fault_pc = 0;
	cpu->fault_opcode = 0;
}

void cps1_m68k_set_irq(int level) {
	M68K* cpu = &g_cps1.cpu;
	if (level > cpu->pending_irq) {
		cpu->pending_irq = level;
	}
}

M68K_FAST_INLINE uint16_t fast_fetch16(M68K* cpu) {
	uint32_t pc = cpu->pc;
	uint16_t value;

	if ((pc < m68k_fast_rom_limit) && ((pc & 1u) == 0u)) {
		value = *(const uint16_t*)(const void*)(m68k_fast_rom + pc);
	} else {
		value = md_read16(pc);
	}
	cpu->pc = pc + 2u;
	cpu->cycles += 4;
	return value;
}

M68K_FAST_INLINE uint32_t fast_fetch32(M68K* cpu) {
	uint32_t hi = fast_fetch16(cpu);
	uint32_t lo = fast_fetch16(cpu);

	return (hi << 16) | lo;
}

static M68K_NOINLINE int m68k_fast_move_slow(M68K* cpu, uint16_t op);

static M68K_NOINLINE int m68k_fast_move(M68K* cpu, uint16_t op) {
	int line = (op >> 12) & 0xF;
	int size = (line == 1) ? 0 : ((line == 2) ? 2 : 1);
	int smode = (op >> 3) & 7;
	int sreg = op & 7;
	int dmode = (op >> 6) & 7;
	int dreg = (op >> 9) & 7;
	uint32_t mask = size_mask(size);
	uint32_t val = 0;
	uint32_t addr = 0;
	int step;

	/* Hot MOVE specializations: keep common data paths compact instead of
	   weaving through the full addressing-mode decision tree. */
	if (smode <= 1) {
		uint32_t v = ((smode == 0) ? cpu->d[sreg] : cpu->a[sreg]) & mask;

		if ((dmode == 2) || (dmode == 3) || (dmode == 5)) {
			addr = cpu->a[dreg];
			if (dmode == 3) {
				uint32_t inc = (uint32_t)(1u << size);

				if ((size == 0) && (dreg == 7)) {
					inc = 2u;
				}
				cpu->a[dreg] = addr + inc;
			} else if (dmode == 5) {
				addr += (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
			}
			cpu->cycles += 4;
			if (size == 0) {
				md_write8(addr, (uint8_t)v);
			} else if (size == 1) {
				md_write16(addr, (uint16_t)v);
			} else {
				md_write32(addr, v);
			}
			set_logic_flags(cpu, v, size);
			return 1;
		}
		if (dmode == 0) {
			if (size == 0) {
				cpu->d[dreg] = (cpu->d[dreg] & 0xFFFFFF00u) | v;
			} else if (size == 1) {
				cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | v;
			} else {
				cpu->d[dreg] = v;
			}
			set_logic_flags(cpu, v, size);
			return 1;
		}
		if ((dmode == 1) && (size != 0)) {
			cpu->a[dreg] = (size == 1) ? (uint32_t)(int32_t)(int16_t)v : v;
			return 1;
		}
	}
	if ((dmode == 0) && ((smode == 2) || (smode == 3) || (smode == 5))) {
		addr = cpu->a[sreg];
		if (smode == 3) {
			uint32_t inc = (uint32_t)(1u << size);

			if ((size == 0) && (sreg == 7)) {
				inc = 2u;
			}
			cpu->a[sreg] = addr + inc;
		} else if (smode == 5) {
			addr += (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
		}
		cpu->cycles += 4;
		if (size == 0) {
			val = md_read8(addr);
		} else if (size == 1) {
			val = md_read16(addr);
		} else {
			val = md_read32(addr);
		}
		val &= mask;
		if (size == 0) {
			cpu->d[dreg] = (cpu->d[dreg] & 0xFFFFFF00u) | val;
		} else if (size == 1) {
			cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | val;
		} else {
			cpu->d[dreg] = val;
		}
		set_logic_flags(cpu, val, size);
		return 1;
	}
	if ((dmode == 5) && (smode == 7) && (sreg == 4)) {
		if (size == 0) {
			val = fast_fetch16(cpu) & 0xFFu;
		} else if (size == 1) {
			val = fast_fetch16(cpu);
		} else {
			val = fast_fetch32(cpu);
		}
		addr = cpu->a[dreg] + (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
		cpu->cycles += 4;
		if (size == 0) {
			md_write8(addr, (uint8_t)val);
		} else if (size == 1) {
			md_write16(addr, (uint16_t)val);
		} else {
			md_write32(addr, val);
		}
		set_logic_flags(cpu, val, size);
		return 1;
	}
	if ((dmode == 5) && (smode >= 2) && (smode <= 5)) {
		uint32_t src_addr = cpu->a[sreg];

		if ((smode == 3) || (smode == 4)) {
			uint32_t inc = (uint32_t)(1u << size);

			if ((size == 0) && (sreg == 7)) {
				inc = 2u;
			}
			if (smode == 3) {
				cpu->a[sreg] = src_addr + inc;
			} else {
				src_addr -= inc;
				cpu->a[sreg] = src_addr;
			}
		} else if (smode == 5) {
			src_addr += (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
		}
		cpu->cycles += 4;
		if (size == 0) {
			val = md_read8(src_addr);
		} else if (size == 1) {
			val = md_read16(src_addr);
		} else {
			val = md_read32(src_addr);
		}
		val &= mask;
		addr = cpu->a[dreg] + (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
		cpu->cycles += 4;
		if (size == 0) {
			md_write8(addr, (uint8_t)val);
		} else if (size == 1) {
			md_write16(addr, (uint16_t)val);
		} else {
			md_write32(addr, val);
		}
		set_logic_flags(cpu, val, size);
		return 1;
	}
	if ((dmode == 1) && (size != 0) && (smode >= 2) && (smode <= 5)) {
		addr = cpu->a[sreg];
		if ((smode == 3) || (smode == 4)) {
			uint32_t inc = (uint32_t)(1u << size);

			if ((size == 0) && (sreg == 7)) {
				inc = 2u;
			}
			if (smode == 3) {
				cpu->a[sreg] = addr + inc;
			} else {
				addr -= inc;
				cpu->a[sreg] = addr;
			}
		} else if (smode == 5) {
			addr += (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
		}
		cpu->cycles += 4;
		if (size == 1) {
			val = md_read16(addr) & 0xFFFFu;
			cpu->a[dreg] = (uint32_t)(int32_t)(int16_t)val;
		} else {
			val = md_read32(addr);
			cpu->a[dreg] = val;
		}
		return 1;
	}

	return m68k_fast_move_slow(cpu, op);
}

static M68K_NOINLINE int m68k_fast_move_slow(M68K* cpu, uint16_t op) {
	int line = (op >> 12) & 0xF;
	int size = (line == 1) ? 0 : ((line == 2) ? 2 : 1);
	int smode = (op >> 3) & 7;
	int sreg = op & 7;
	int dmode = (op >> 6) & 7;
	int dreg = (op >> 9) & 7;
	uint32_t mask = size_mask(size);
	uint32_t val = 0;
	uint32_t addr = 0;
	int step;

	if ((smode > 6) && !((smode == 7) && (sreg <= 4))) {
		return 0;
	}
	if ((dmode > 6) && !((dmode == 7) && (dreg <= 1))) {
		return 0;
	}
	if ((dmode == 1) && (size == 0)) {
		return 0;
	}

	if (dmode == 0) {
		if (smode == 0) {
			val = cpu->d[sreg] & mask;
			set_dreg(cpu, dreg, size, val);
			set_logic_flags(cpu, val, size);
			return 1;
		}
		if (smode == 1) {
			val = cpu->a[sreg] & mask;
			set_dreg(cpu, dreg, size, val);
			set_logic_flags(cpu, val, size);
			return 1;
		}
		if ((smode >= 2) && (smode <= 5)) {
			if (smode == 2) {
				addr = cpu->a[sreg];
			} else if (smode == 3) {
				step = 1 << size;
				if ((size == 0) && (sreg == 7)) {
					step = 2;
				}
				addr = cpu->a[sreg];
				cpu->a[sreg] += (uint32_t)step;
			} else if (smode == 4) {
				step = 1 << size;
				if ((size == 0) && (sreg == 7)) {
					step = 2;
				}
				cpu->a[sreg] -= (uint32_t)step;
				addr = cpu->a[sreg];
			} else {
				addr = cpu->a[sreg] + (int32_t)(int16_t)fast_fetch16(cpu);
			}
			cpu->cycles += 4;
			if (size == 0) {
				val = md_read8(addr);
			} else if (size == 1) {
				val = md_read16(addr);
			} else {
				val = md_read32(addr);
			}
			val &= mask;
			set_dreg(cpu, dreg, size, val);
			set_logic_flags(cpu, val, size);
			return 1;
		}
	}

	if ((smode <= 1) && (dmode >= 2) && (dmode <= 5)) {
		val = ((smode == 0) ? cpu->d[sreg] : cpu->a[sreg]) & mask;
		if (dmode == 2) {
			addr = cpu->a[dreg];
		} else if (dmode == 3) {
			step = 1 << size;
			if ((size == 0) && (dreg == 7)) {
				step = 2;
			}
			addr = cpu->a[dreg];
			cpu->a[dreg] += (uint32_t)step;
		} else if (dmode == 4) {
			step = 1 << size;
			if ((size == 0) && (dreg == 7)) {
				step = 2;
			}
			cpu->a[dreg] -= (uint32_t)step;
			addr = cpu->a[dreg];
		} else {
			addr = cpu->a[dreg] + (int32_t)(int16_t)fast_fetch16(cpu);
		}
		cpu->cycles += 4;
		if (size == 0) {
			md_write8(addr, (uint8_t)val);
		} else if (size == 1) {
			md_write16(addr, (uint16_t)val);
		} else {
			md_write32(addr, val);
		}
		set_logic_flags(cpu, val, size);
		return 1;
	}

	if (dmode == 1) {
		if (smode <= 1) {
			val = ((smode == 0) ? cpu->d[sreg] : cpu->a[sreg]) & mask;
		} else if ((smode >= 2) && (smode <= 5)) {
			if (smode == 2) {
				addr = cpu->a[sreg];
			} else if (smode == 3) {
				step = 1 << size;
				if ((size == 0) && (sreg == 7)) {
					step = 2;
				}
				addr = cpu->a[sreg];
				cpu->a[sreg] += (uint32_t)step;
			} else if (smode == 4) {
				step = 1 << size;
				if ((size == 0) && (sreg == 7)) {
					step = 2;
				}
				cpu->a[sreg] -= (uint32_t)step;
				addr = cpu->a[sreg];
			} else {
				addr = cpu->a[sreg] + (int32_t)(int16_t)fast_fetch16(cpu);
			}
			cpu->cycles += 4;
			if (size == 0) {
				val = md_read8(addr);
			} else if (size == 1) {
				val = md_read16(addr);
			} else {
				val = md_read32(addr);
			}
		} else {
			val = 0;
			goto generic_move;
		}
		val &= mask;
		cpu->a[dreg] = (size == 1) ? (uint32_t)(int32_t)(int16_t)val : val;
		return 1;
	}

	if ((smode == 7) && (sreg == 4) && (dmode >= 2) && (dmode <= 5)) {
		if (size == 0) {
			val = fast_fetch16(cpu) & 0xFFu;
		} else if (size == 1) {
			val = fast_fetch16(cpu);
		} else {
			val = fast_fetch32(cpu);
		}
		val &= mask;
		if (dmode == 2) {
			addr = cpu->a[dreg];
		} else if (dmode == 3) {
			step = 1 << size;
			if ((size == 0) && (dreg == 7)) {
				step = 2;
			}
			addr = cpu->a[dreg];
			cpu->a[dreg] += (uint32_t)step;
		} else if (dmode == 4) {
			step = 1 << size;
			if ((size == 0) && (dreg == 7)) {
				step = 2;
			}
			cpu->a[dreg] -= (uint32_t)step;
			addr = cpu->a[dreg];
		} else {
			addr = cpu->a[dreg] + (int32_t)(int16_t)fast_fetch16(cpu);
		}
		cpu->cycles += 4;
		if (size == 0) {
			md_write8(addr, (uint8_t)val);
		} else if (size == 1) {
			md_write16(addr, (uint16_t)val);
		} else {
			md_write32(addr, val);
		}
		set_logic_flags(cpu, val, size);
		return 1;
	}

generic_move:
	switch (smode) {
		case 0:
			val = cpu->d[sreg];
			break;
		case 1:
			val = cpu->a[sreg];
			break;
		case 2:
			addr = cpu->a[sreg];
			goto move_load;
		case 3:
			step = 1 << size;
			if ((size == 0) && (sreg == 7)) {
				step = 2;
			}
			addr = cpu->a[sreg];
			cpu->a[sreg] += (uint32_t)step;
			goto move_load;
		case 4:
			step = 1 << size;
			if ((size == 0) && (sreg == 7)) {
				step = 2;
			}
			cpu->a[sreg] -= (uint32_t)step;
			addr = cpu->a[sreg];
			goto move_load;
		case 5: {
			int16_t disp = (int16_t)fast_fetch16(cpu);

			addr = cpu->a[sreg] + (int32_t)disp;
			goto move_load;
		}
		case 6: {
			uint16_t ext = fast_fetch16(cpu);
			int32_t idx;
			int32_t disp = (int8_t)(ext & 0xFF);

			if (ext & 0x8000u) {
				idx = (int32_t)cpu->a[(ext >> 12) & 7];
			} else {
				idx = (int32_t)cpu->d[(ext >> 12) & 7];
			}
			if ((ext & 0x0800u) == 0) {
				idx = (int16_t)idx;
			}
			addr = cpu->a[sreg] + (uint32_t)(idx + disp);
			goto move_load;
		}
		default:
			if (sreg == 0) {
				addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
				goto move_load;
			}
			if (sreg == 1) {
				addr = fast_fetch32(cpu);
				goto move_load;
			}
			if (sreg == 2) {
				uint32_t base = cpu->pc;
				int16_t disp = (int16_t)fast_fetch16(cpu);

				addr = base + (int32_t)disp;
				goto move_load;
			}
			if (sreg == 3) {
				uint32_t base = cpu->pc;
				uint16_t ext = fast_fetch16(cpu);
				int32_t idx;
				int32_t disp = (int8_t)(ext & 0xFF);

				if (ext & 0x8000u) {
					idx = (int32_t)cpu->a[(ext >> 12) & 7];
				} else {
					idx = (int32_t)cpu->d[(ext >> 12) & 7];
				}
				if ((ext & 0x0800u) == 0) {
					idx = (int16_t)idx;
				}
				addr = base + (uint32_t)(idx + disp);
				goto move_load;
			}
			if (size == 0) {
				val = (uint32_t)fast_fetch16(cpu) & 0xFFu;
			} else if (size == 1) {
				val = fast_fetch16(cpu);
			} else {
				val = fast_fetch32(cpu);
			}
			goto move_store;
	}
	val &= mask;
	goto move_store;

move_load:
	cpu->cycles += 4;
	if (size == 0) {
		val = md_read8(addr);
	} else if (size == 1) {
		val = md_read16(addr);
	} else {
		val = md_read32(addr);
	}
	val &= mask;

move_store:
	switch (dmode) {
		case 0:
			set_dreg(cpu, dreg, size, val);
			set_logic_flags(cpu, val, size);
			break;
		case 1:
			if (size == 1) {
				cpu->a[dreg] = (uint32_t)(int32_t)(int16_t)val;
			} else {
				cpu->a[dreg] = val;
			}
			break;
		case 2:
			addr = cpu->a[dreg];
			goto move_write;
		case 3:
			step = 1 << size;
			if ((size == 0) && (dreg == 7)) {
				step = 2;
			}
			addr = cpu->a[dreg];
			cpu->a[dreg] += (uint32_t)step;
			goto move_write;
		case 4:
			step = 1 << size;
			if ((size == 0) && (dreg == 7)) {
				step = 2;
			}
			cpu->a[dreg] -= (uint32_t)step;
			addr = cpu->a[dreg];
			goto move_write;
		case 5: {
			int16_t disp = (int16_t)fast_fetch16(cpu);

			addr = cpu->a[dreg] + (int32_t)disp;
			goto move_write;
		}
		case 6: {
			uint16_t ext = fast_fetch16(cpu);
			int32_t idx;
			int32_t disp = (int8_t)(ext & 0xFF);

			if (ext & 0x8000u) {
				idx = (int32_t)cpu->a[(ext >> 12) & 7];
			} else {
				idx = (int32_t)cpu->d[(ext >> 12) & 7];
			}
			if ((ext & 0x0800u) == 0) {
				idx = (int16_t)idx;
			}
			addr = cpu->a[dreg] + (uint32_t)(idx + disp);
			goto move_write;
		}
		default:
			if (dreg == 0) {
				addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
			} else {
				addr = fast_fetch32(cpu);
			}
			goto move_write;
	}
	return 1;

move_write:
	cpu->cycles += 4;
	if (size == 0) {
		md_write8(addr, (uint8_t)val);
	} else if (size == 1) {
		md_write16(addr, (uint16_t)val);
	} else {
		md_write32(addr, val);
	}
	set_logic_flags(cpu, val, size);
	return 1;
}

static int m68k_fast_ea_parse(M68K* cpu, int mode, int reg, int size, EA* ea) {
	ea->kind = EA_MEM;
	ea->reg = reg;
	ea->addr = 0;
	ea->imm = 0;

	switch (mode) {
		case 0:
			ea->kind = EA_DN;
			return 1;
		case 1:
			ea->kind = EA_AN;
			ea->addr = cpu->a[reg];
			return 1;
		case 2:
			ea->addr = cpu->a[reg];
			return 1;
		case 3: {
			int step = 1 << size;

			if ((size == 0) && (reg == 7)) {
				step = 2;
			}
			ea->addr = cpu->a[reg];
			cpu->a[reg] += (uint32_t)step;
			return 1;
		}
		case 4: {
			int step = 1 << size;

			if ((size == 0) && (reg == 7)) {
				step = 2;
			}
			cpu->a[reg] -= (uint32_t)step;
			ea->addr = cpu->a[reg];
			return 1;
		}
		case 5: {
			int16_t disp = (int16_t)fast_fetch16(cpu);

			ea->addr = cpu->a[reg] + (int32_t)disp;
			return 1;
		}
		case 6: {
			uint16_t ext = fast_fetch16(cpu);
			int32_t idx;
			int32_t disp = (int8_t)(ext & 0xFF);

			if (ext & 0x8000u) {
				idx = (int32_t)cpu->a[(ext >> 12) & 7];
			} else {
				idx = (int32_t)cpu->d[(ext >> 12) & 7];
			}
			if ((ext & 0x0800u) == 0) {
				idx = (int16_t)idx;
			}
			ea->addr = cpu->a[reg] + (uint32_t)(idx + disp);
			return 1;
		}
		case 7:
			if (reg == 0) {
				ea->addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
				return 1;
			}
			if (reg == 1) {
				ea->addr = fast_fetch32(cpu);
				return 1;
			}
			if (reg == 2) {
				uint32_t base = cpu->pc;
				int16_t disp = (int16_t)fast_fetch16(cpu);

				ea->addr = base + (int32_t)disp;
				return 1;
			}
			if (reg == 3) {
				uint32_t base = cpu->pc;
				uint16_t ext = fast_fetch16(cpu);
				int32_t idx;
				int32_t disp = (int8_t)(ext & 0xFF);

				if (ext & 0x8000u) {
					idx = (int32_t)cpu->a[(ext >> 12) & 7];
				} else {
					idx = (int32_t)cpu->d[(ext >> 12) & 7];
				}
				if ((ext & 0x0800u) == 0) {
					idx = (int16_t)idx;
				}
				ea->addr = base + (uint32_t)(idx + disp);
				return 1;
			}
			if (reg == 4) {
				ea->kind = EA_IMM;
				if (size == 0) {
					ea->imm = (uint32_t)fast_fetch16(cpu) & 0xFFu;
				} else if (size == 1) {
					ea->imm = fast_fetch16(cpu);
				} else {
					ea->imm = fast_fetch32(cpu);
				}
				return 1;
			}
			return 0;
		default:
			return 0;
	}
}

static uint32_t m68k_fast_ea_get(M68K* cpu, const EA* ea, int size) {
	uint32_t mask = size_mask(size);
	uint32_t value;

	switch (ea->kind) {
		case EA_DN:
			return cpu->d[ea->reg] & mask;
		case EA_AN:
			return cpu->a[ea->reg] & mask;
		case EA_IMM:
			return ea->imm & mask;
		default:
			cpu->cycles += 4;
			if (size == 0) {
				value = md_read8(ea->addr);
			} else if (size == 1) {
				value = md_read16(ea->addr);
			} else {
				value = md_read32(ea->addr);
			}
			return value & mask;
	}
}

static void m68k_fast_ea_put(M68K* cpu, const EA* ea, int size, uint32_t value) {
	if (ea->kind == EA_DN) {
		set_dreg(cpu, ea->reg, size, value);
	} else if (ea->kind == EA_AN) {
		cpu->a[ea->reg] = value;
	} else {
		cpu->cycles += 4;
		if (size == 0) {
			md_write8(ea->addr, (uint8_t)value);
		} else if (size == 1) {
			md_write16(ea->addr, (uint16_t)value);
		} else {
			md_write32(ea->addr, value);
		}
	}
}

static M68K_NOINLINE int m68k_fast_lea(M68K* cpu, uint16_t op) {
	int an = (op >> 9) & 7;
	int mode = (op >> 3) & 7;
	int reg = op & 7;

	switch (mode) {
		case 1:
		case 2:
			cpu->a[an] = cpu->a[reg];
			return 1;
		case 5: {
			int16_t disp = (int16_t)fast_fetch16(cpu);

			cpu->a[an] = cpu->a[reg] + (int32_t)disp;
			return 1;
		}
		case 6: {
			uint16_t ext = fast_fetch16(cpu);
			int32_t idx;
			int32_t disp = (int8_t)(ext & 0xFF);

			if (ext & 0x8000u) {
				idx = (int32_t)cpu->a[(ext >> 12) & 7];
			} else {
				idx = (int32_t)cpu->d[(ext >> 12) & 7];
			}
			if ((ext & 0x0800u) == 0) {
				idx = (int16_t)idx;
			}
			cpu->a[an] = cpu->a[reg] + (uint32_t)(idx + disp);
			return 1;
		}
		case 7:
			if (reg == 0) {
				int16_t disp = (int16_t)fast_fetch16(cpu);

				cpu->a[an] = (uint32_t)(int32_t)disp;
				return 1;
			}
			if (reg == 1) {
				cpu->a[an] = fast_fetch32(cpu);
				return 1;
			}
			if (reg == 2) {
				uint32_t base = cpu->pc;
				int16_t disp = (int16_t)fast_fetch16(cpu);

				cpu->a[an] = base + (int32_t)disp;
				return 1;
			}
			if (reg == 3) {
				uint32_t base = cpu->pc;
				uint16_t ext = fast_fetch16(cpu);
				int32_t idx;
				int32_t disp = (int8_t)(ext & 0xFF);

				if (ext & 0x8000u) {
					idx = (int32_t)cpu->a[(ext >> 12) & 7];
				} else {
					idx = (int32_t)cpu->d[(ext >> 12) & 7];
				}
				if ((ext & 0x0800u) == 0) {
					idx = (int16_t)idx;
				}
				cpu->a[an] = base + (uint32_t)(idx + disp);
				return 1;
			}
			return 0;
		default:
			return 0;
	}
}

static M68K_NOINLINE int m68k_fast_imm(M68K* cpu, uint16_t op) {
	int group = (op >> 9) & 7;
	int size = (op >> 6) & 3;
	int dn = op & 7;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	int dsize;
	uint32_t imm;
	uint32_t mask;
	uint32_t dst;
	uint32_t res;
	EA ea;

	if ((op & 0x0100u) || ((op & 0xFE00u) == 0x0800u)) {
		return 0;
	}
	if ((group == 4) || (group == 7)) {
		return 0;
	}
	if (((op & 0x003Fu) == 0x003Cu) && ((group == 0) || (group == 1) || (group == 5))) {
		return 0;
	}
	if ((mode == 7) && (reg > 1)) {
		return 0;
	}

	dsize = (size == 3) ? 2 : size;
	if (dsize == 0) {
		imm = (uint32_t)fast_fetch16(cpu) & 0xFFu;
	} else if (dsize == 1) {
		imm = fast_fetch16(cpu);
	} else {
		imm = fast_fetch32(cpu);
	}
	mask = size_mask(dsize);
	if (mode == 0) {
		dst = cpu->d[dn] & mask;
		switch (group) {
			case 0:
				res = dst | imm;
				set_dreg(cpu, dn, dsize, res);
				set_logic_flags(cpu, res, dsize);
				break;
			case 1:
				res = dst & imm;
				set_dreg(cpu, dn, dsize, res);
				set_logic_flags(cpu, res, dsize);
				break;
			case 2:
				res = sub_flags(cpu, dst, imm, 0, dsize, 0);
				set_dreg(cpu, dn, dsize, res);
				break;
			case 3:
				res = add_flags(cpu, dst, imm, 0, dsize, 0);
				set_dreg(cpu, dn, dsize, res);
				break;
			case 5:
				res = dst ^ imm;
				set_dreg(cpu, dn, dsize, res);
				set_logic_flags(cpu, res, dsize);
				break;
			default:
				cmp_flags(cpu, dst, imm, dsize);
				break;
		}
		return 1;
	}

	if (!m68k_fast_ea_parse(cpu, mode, reg, dsize, &ea)) {
		return 0;
	}
	dst = m68k_fast_ea_get(cpu, &ea, dsize);
	switch (group) {
		case 0:
			res = dst | imm;
			m68k_fast_ea_put(cpu, &ea, dsize, res);
			set_logic_flags(cpu, res, dsize);
			break;
		case 1:
			res = dst & imm;
			m68k_fast_ea_put(cpu, &ea, dsize, res);
			set_logic_flags(cpu, res, dsize);
			break;
		case 2:
			res = sub_flags(cpu, dst, imm, 0, dsize, 0);
			m68k_fast_ea_put(cpu, &ea, dsize, res);
			break;
		case 3:
			res = add_flags(cpu, dst, imm, 0, dsize, 0);
			m68k_fast_ea_put(cpu, &ea, dsize, res);
			break;
		case 5:
			res = dst ^ imm;
			m68k_fast_ea_put(cpu, &ea, dsize, res);
			set_logic_flags(cpu, res, dsize);
			break;
		default:
			cmp_flags(cpu, dst, imm, dsize);
			break;
	}
	return 1;
}

static M68K_NOINLINE int m68k_fast_tst(M68K* cpu, uint16_t op) {
	int size = (op >> 6) & 3;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	uint32_t mask;
	uint32_t val;
	uint32_t addr;
	int direct_read = 0;
	int step;

	if (size == 3) {
		return 0;
	}
	mask = size_mask(size);

	switch (mode) {
		case 0:
			val = cpu->d[reg];
			break;
		case 1:
			val = cpu->a[reg];
			break;
		case 2:
			addr = cpu->a[reg];
			goto tst_load;
		case 3:
			step = 1 << size;
			if ((size == 0) && (reg == 7)) {
				step = 2;
			}
			addr = cpu->a[reg];
			cpu->a[reg] += (uint32_t)step;
			goto tst_load;
		case 4:
			step = 1 << size;
			if ((size == 0) && (reg == 7)) {
				step = 2;
			}
			cpu->a[reg] -= (uint32_t)step;
			addr = cpu->a[reg];
			goto tst_load;
		case 5: {
			int16_t disp = (int16_t)fast_fetch16(cpu);

			addr = cpu->a[reg] + (int32_t)disp;
			goto tst_load;
		}
		case 7:
			if (reg == 0) {
				addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
				goto tst_load;
			}
			if (reg == 1) {
				addr = fast_fetch32(cpu);
				cpu->cycles += 4;
				direct_read = 1;
				goto tst_load;
			}
			return 0;
		default:
			return 0;
	}
	val &= mask;
	goto tst_flags;

tst_load:
	if (!direct_read) {
		cpu->cycles += 4;
	}
	if (size == 0) {
		val = md_read8(addr);
	} else if (size == 1) {
		val = md_read16(addr);
	} else {
		val = md_read32(addr);
	}
	val &= mask;

tst_flags: {
	uint32_t sr = cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C);

	if ((val & size_sign(size)) != 0) {
		sr |= FLAG_N;
	}
	if (val == 0) {
		sr |= FLAG_Z;
	}
	cpu->sr = sr;
}
	return 1;
}

static M68K_NOINLINE int m68k_fast_clr(M68K* cpu, uint16_t op) {
	int size = (op >> 6) & 3;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	EA ea;

	if (size == 3) {
		return 0;
	}
	if (!m68k_fast_ea_parse(cpu, mode, reg, size, &ea)) {
		return 0;
	}
	(void)m68k_fast_ea_get(cpu, &ea, size);
	m68k_fast_ea_put(cpu, &ea, size, 0);
	flag_set(cpu, FLAG_N, 0);
	flag_set(cpu, FLAG_Z, 1);
	flag_set(cpu, FLAG_V, 0);
	flag_set(cpu, FLAG_C, 0);
	return 1;
}

static M68K_NOINLINE int m68k_fast_unary_dn(M68K* cpu, uint16_t op) {
	int opk = (op >> 9) & 3;
	int size = (op >> 6) & 3;
	int reg = op & 7;
	uint32_t mask;
	uint32_t val;
	uint32_t res;

	if (size == 3) {
		return 0;
	}
	if (op & 0x0038u) {
		return 0;
	}
	mask = size_mask(size);
	val = cpu->d[reg] & mask;

	if (opk == 0) {
		res = sub_flags(cpu, 0, val, (uint32_t)flag_get(cpu, FLAG_X), size, 1);
		set_dreg(cpu, reg, size, res);
	} else if (opk == 1) {
		set_dreg(cpu, reg, size, 0);
		flag_set(cpu, FLAG_N, 0);
		flag_set(cpu, FLAG_Z, 1);
		flag_set(cpu, FLAG_V, 0);
		flag_set(cpu, FLAG_C, 0);
	} else if (opk == 2) {
		res = sub_flags(cpu, 0, val, 0, size, 0);
		set_dreg(cpu, reg, size, res);
	} else {
		res = (~val) & mask;
		set_dreg(cpu, reg, size, res);
		set_logic_flags(cpu, res, size);
	}
	return 1;
}

static M68K_NOINLINE int m68k_fast_alu_slow(M68K* cpu, uint16_t op);

static M68K_NOINLINE int m68k_fast_alu(M68K* cpu, uint16_t op) {
	int line = (op >> 12) & 0xF;
	int reg = (op >> 9) & 7;
	int opmode = (op >> 6) & 7;
	int mode = (op >> 3) & 7;
	int sreg = op & 7;
	uint32_t mask;
	uint32_t src;
	uint32_t dst;
	uint32_t res;
	uint32_t addr;
	int size;
	EA ea;

	/* Hot register/memory forms of ADD/SUB/CMP/CMPA. */
	if ((line == 0x9) || (line == 0xD)) {
		int is_sub = (line == 0x9);

		if ((opmode <= 2) && (mode == 0)) {
			size = opmode;
			mask = size_mask(size);
			dst = cpu->d[reg] & mask;
			src = cpu->d[sreg] & mask;
			res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
			if (size == 0) {
				cpu->d[reg] = (cpu->d[reg] & 0xFFFFFF00u) | (res & 0xFFu);
			} else if (size == 1) {
				cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | (res & 0xFFFFu);
			} else {
				cpu->d[reg] = res;
			}
			return 1;
		}
		if ((opmode >= 4) && (opmode <= 6) && ((mode == 2) || (mode == 3) || (mode == 5))) {
			size = opmode - 4;
			mask = size_mask(size);
			addr = cpu->a[sreg];
			if (mode == 3) {
				uint32_t inc = (uint32_t)(1u << size);

				if ((size == 0) && (sreg == 7)) {
					inc = 2u;
				}
				cpu->a[sreg] = addr + inc;
			} else if (mode == 5) {
				addr += (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
			}
			cpu->cycles += 4;
			if (size == 0) {
				dst = md_read8(addr) & mask;
			} else if (size == 1) {
				dst = md_read16(addr) & mask;
			} else {
				dst = md_read32(addr);
			}
			src = cpu->d[reg] & mask;
			res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
			cpu->cycles += 4;
			if (size == 0) {
				md_write8(addr, (uint8_t)res);
			} else if (size == 1) {
				md_write16(addr, (uint16_t)res);
			} else {
				md_write32(addr, res);
			}
			return 1;
		}
	}
	if ((line == 0xB) && ((opmode == 3) || (opmode == 7))) {
		if (mode == 0) {
			src = cpu->d[sreg];
		} else if (mode == 1) {
			src = cpu->a[sreg];
		} else {
			src = 0;
		}
		if ((mode == 0) || (mode == 1)) {
			size = (opmode == 3) ? 1 : 2;
			mask = size_mask(size);
			src &= mask;
			if (size == 1) {
				src = (uint32_t)(int32_t)(int16_t)src;
			}
			cmp_flags(cpu, cpu->a[reg], src, 2);
			return 1;
		}
	}
	if ((line == 0xB) && (opmode <= 2) && ((mode == 2) || (mode == 3) || (mode == 5))) {
		size = opmode;
		mask = size_mask(size);
		addr = cpu->a[sreg];
		if (mode == 3) {
			uint32_t inc = (uint32_t)(1u << size);

			if ((size == 0) && (sreg == 7)) {
				inc = 2u;
			}
			cpu->a[sreg] = addr + inc;
		} else if (mode == 5) {
			addr += (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
		}
		cpu->cycles += 4;
		if (size == 0) {
			src = md_read8(addr) & mask;
		} else if (size == 1) {
			src = md_read16(addr) & mask;
		} else {
			src = md_read32(addr);
		}
		cmp_flags(cpu, cpu->d[reg] & mask, src, size);
		return 1;
	}
	return m68k_fast_alu_slow(cpu, op);
}

static M68K_NOINLINE int m68k_fast_alu_slow(M68K* cpu, uint16_t op) {
	int line = (op >> 12) & 0xF;
	int reg = (op >> 9) & 7;
	int opmode = (op >> 6) & 7;
	int mode = (op >> 3) & 7;
	int sreg = op & 7;
	uint32_t mask;
	uint32_t src;
	uint32_t dst;
	uint32_t res;
	uint32_t addr;
	int size;
	EA ea;

	if ((line == 8) || (line == 0xC)) {
		int is_and = (line == 0xC);

		if (is_and) {
			int rx = (op >> 9) & 7;
			int ry = op & 7;

			if ((op & 0xF1F8u) == 0xC140u) {
				uint32_t t = cpu->d[rx];

				cpu->d[rx] = cpu->d[ry];
				cpu->d[ry] = t;
				return 1;
			}
			if ((op & 0xF1F8u) == 0xC148u) {
				uint32_t t = cpu->a[rx];

				cpu->a[rx] = cpu->a[ry];
				cpu->a[ry] = t;
				return 1;
			}
			if ((op & 0xF1F8u) == 0xC188u) {
				uint32_t t = cpu->d[rx];

				cpu->d[rx] = cpu->a[ry];
				cpu->a[ry] = t;
				return 1;
			}
		}
		if ((opmode == 3) || (opmode == 7)) {
			if (!is_and) {
				return 0;
			}
			{
				uint32_t src;

				if (mode == 0) {
					src = cpu->d[sreg] & 0xFFFFu;
				} else if ((mode == 7) && (sreg == 4)) {
					src = fast_fetch16(cpu);
				} else {
					return 0;
				}
				if (opmode == 7) {
					res = (uint32_t)((int32_t)(int16_t)cpu->d[reg] * (int32_t)(int16_t)src);
				} else {
					res = (uint32_t)((uint32_t)(uint16_t)cpu->d[reg] * (uint32_t)(uint16_t)src);
				}
				cpu->d[reg] = res;
				{
					uint32_t sr = cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C);

					if ((res & 0x80000000u) != 0) {
						sr |= FLAG_N;
					}
					if (res == 0) {
						sr |= FLAG_Z;
					}
					cpu->sr = sr;
				}
				return 1;
			}
		}
		if (opmode < 4) {
			size = opmode;
			mask = size_mask(size);
			if (mode != 0) {
				if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
					return 0;
				}
				src = m68k_fast_ea_get(cpu, &ea, size);
			} else {
				src = cpu->d[sreg] & mask;
			}
			dst = cpu->d[reg] & mask;
			res = is_and ? (dst & src) : (dst | src);
			set_dreg(cpu, reg, size, res);
			set_logic_flags(cpu, res, size);
			return 1;
		}
		if ((opmode == 4) && (mode <= 1)) {
			return 0;
		}
		size = opmode - 4;
		mask = size_mask(size);
		if (mode == 0) {
			src = cpu->d[reg] & mask;
			dst = cpu->d[sreg] & mask;
			res = is_and ? (dst & src) : (dst | src);
			set_dreg(cpu, sreg, size, res);
			set_logic_flags(cpu, res, size);
			return 1;
		}
		if ((mode == 7) && (sreg == 4)) {
			return 0;
		}
		if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
			return 0;
		}
		src = cpu->d[reg] & mask;
		dst = m68k_fast_ea_get(cpu, &ea, size);
		res = is_and ? (dst & src) : (dst | src);
		m68k_fast_ea_put(cpu, &ea, size, res);
		set_logic_flags(cpu, res, size);
		return 1;
	}
	if ((line == 9) || (line == 0xD)) {
		int is_sub = (line == 9);

		if ((opmode == 3) || (opmode == 7)) {
			size = (opmode == 3) ? 1 : 2;
			mask = size_mask(size);
			if (mode == 0) {
				src = cpu->d[sreg] & mask;
			} else if (mode == 1) {
				src = cpu->a[sreg] & mask;
			} else {
				if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
					return 0;
				}
				src = m68k_fast_ea_get(cpu, &ea, size);
			}
			if (size == 1) {
				src = (uint32_t)(int32_t)(int16_t)src;
			}
			if (is_sub) {
				cpu->a[reg] -= src;
			} else {
				cpu->a[reg] += src;
			}
			return 1;
		}
		if (opmode <= 2) {
			size = opmode;
			mask = size_mask(size);
			if (mode == 0) {
				src = cpu->d[sreg] & mask;
			} else if (mode == 1) {
				src = cpu->a[sreg] & mask;
			} else {
				if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
					return 0;
				}
				src = m68k_fast_ea_get(cpu, &ea, size);
			}
			dst = cpu->d[reg] & mask;
			res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
			set_dreg(cpu, reg, size, res);
			return 1;
		}
		size = opmode - 4;
		if ((mode == 0) || (mode == 1)) {
			return 0;
		}
		if ((mode == 7) && (sreg == 4)) {
			return 0;
		}
		mask = size_mask(size);
		if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
			return 0;
		}
		src = cpu->d[reg] & mask;
		dst = m68k_fast_ea_get(cpu, &ea, size);
		res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
		m68k_fast_ea_put(cpu, &ea, size, res);
		return 1;
	}
	if (line != 0xB) {
		return 0;
	}

	if ((opmode == 3) || (opmode == 7)) {
		size = (opmode == 3) ? 1 : 2;
		mask = size_mask(size);
		if (mode == 0) {
			src = cpu->d[sreg] & mask;
		} else if (mode == 1) {
			src = cpu->a[sreg] & mask;
		} else {
			if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
				return 0;
			}
			src = m68k_fast_ea_get(cpu, &ea, size);
		}
		if (size == 1) {
			src = (uint32_t)(int32_t)(int16_t)src;
		}
		cmp_flags(cpu, cpu->a[reg], src, 2);
		return 1;
	}
	if (opmode <= 2) {
		size = opmode;
		mask = size_mask(size);
		if (mode == 0) {
			src = cpu->d[sreg] & mask;
			dst = cpu->d[reg] & mask;
			cmp_flags(cpu, dst, src, size);
			return 1;
		}
		if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
			return 0;
		}
		src = m68k_fast_ea_get(cpu, &ea, size);
		dst = cpu->d[reg] & mask;
		cmp_flags(cpu, dst, src, size);
		return 1;
	}
	size = opmode - 4;
	if (mode == 1) {
		return 0;
	}
	mask = size_mask(size);
	if (mode == 0) {
		src = cpu->d[reg] & mask;
		dst = cpu->d[sreg] & mask;
		res = dst ^ src;
		set_dreg(cpu, sreg, size, res);
		set_logic_flags(cpu, res, size);
		return 1;
	}
	if ((mode == 7) && (sreg == 4)) {
		return 0;
	}
	if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea)) {
		return 0;
	}
	src = cpu->d[reg] & mask;
	dst = m68k_fast_ea_get(cpu, &ea, size);
	res = dst ^ src;
	m68k_fast_ea_put(cpu, &ea, size, res);
	set_logic_flags(cpu, res, size);
	return 1;
}

static int m68k_fast_bit(M68K* cpu, uint16_t op, int dynamic) {
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	int op_type = (op >> 6) & 3;
	int is_dn = (mode == 0);
	uint32_t bit;
	uint32_t bit_mask;
	uint32_t val;
	int old_bit;
	EA ea;

	if ((mode == 7) && (reg > 1)) {
		return 0;
	}
	if (dynamic) {
		bit = cpu->d[(op >> 9) & 7];
	} else {
		bit = fast_fetch16(cpu);
	}
	if (is_dn) {
		bit &= 31u;
		bit_mask = 1u << bit;
		val = cpu->d[reg];
		old_bit = (val & bit_mask) != 0;
		flag_set(cpu, FLAG_Z, !old_bit);
		if (op_type == 1) {
			val ^= bit_mask;
		} else if (op_type == 2) {
			val &= ~bit_mask;
		} else if (op_type == 3) {
			val |= bit_mask;
		}
		if (op_type != 0) {
			cpu->d[reg] = val;
		}
		return 1;
	}

	bit &= 7u;
	bit_mask = 1u << bit;
	if (!m68k_fast_ea_parse(cpu, mode, reg, 0, &ea)) {
		return 0;
	}
	val = m68k_fast_ea_get(cpu, &ea, 0);
	old_bit = (val & bit_mask) != 0;
	flag_set(cpu, FLAG_Z, !old_bit);
	if (op_type == 1) {
		val ^= bit_mask;
	} else if (op_type == 2) {
		val &= ~bit_mask;
	} else if (op_type == 3) {
		val |= bit_mask;
	}
	if (op_type != 0) {
		m68k_fast_ea_put(cpu, &ea, 0, val);
	}
	return 1;
}

static M68K_NOINLINE int m68k_fast_addq(M68K* cpu, uint16_t op) {
	int size = (op >> 6) & 3;
	int data = (op >> 9) & 7;
	int sub = (op >> 8) & 1;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	uint32_t dst;
	uint32_t res;
	EA ea;

	if (size == 3) {
		return 0;
	}
	if (data == 0) {
		data = 8;
	}
	if (mode == 1) {
		if (sub) {
			cpu->a[reg] -= (uint32_t)data;
		} else {
			cpu->a[reg] += (uint32_t)data;
		}
		return 1;
	}
	if (mode == 0) {
		dst = cpu->d[reg] & size_mask(size);
		res = sub ? sub_flags(cpu, dst, (uint32_t)data, 0, size, 0) : add_flags(cpu, dst, (uint32_t)data, 0, size, 0);
		set_dreg(cpu, reg, size, res);
		return 1;
	}
	if ((mode == 7) && (reg > 1)) {
		return 0;
	}
	if (!m68k_fast_ea_parse(cpu, mode, reg, size, &ea)) {
		return 0;
	}
	dst = m68k_fast_ea_get(cpu, &ea, size);
	res = sub ? sub_flags(cpu, dst, (uint32_t)data, 0, size, 0) : add_flags(cpu, dst, (uint32_t)data, 0, size, 0);
	m68k_fast_ea_put(cpu, &ea, size, res);
	return 1;
}

static M68K_NOINLINE int m68k_fast_scc(M68K* cpu, uint16_t op) {
	int cc = (op >> 8) & 0xF;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	EA ea;

	if (mode == 0) {
		uint32_t v = m68k_cond_fast(cpu, cc) ? 0xFFu : 0u;

		cpu->d[reg] = (cpu->d[reg] & 0xFFFFFF00u) | v;
		return 1;
	}
	if ((mode == 7) && (reg > 1)) {
		return 0;
	}
	if (!m68k_fast_ea_parse(cpu, mode, reg, 0, &ea)) {
		return 0;
	}
	{
		uint32_t v = m68k_cond_fast(cpu, cc) ? 0xFFu : 0u;

		m68k_fast_ea_put(cpu, &ea, 0, v);
	}
	return 1;
}

static M68K_NOINLINE int m68k_fast_shift_dn(M68K* cpu, uint16_t op) {
	int count_field;
	int dir;
	int size;
	int reg_count;
	int type;
	int reg;
	int count;
	uint32_t val;
	uint32_t res;

	if ((op & 0x00C0u) == 0x00C0u) {
		return 0;
	}
	count_field = (op >> 9) & 7;
	dir = (op >> 8) & 1;
	size = (op >> 6) & 3;
	reg_count = (op >> 5) & 1;
	type = (op >> 3) & 3;
	reg = op & 7;
	if (size == 3) {
		return 0;
	}
	count = reg_count ? (int)(cpu->d[count_field] & 0x3Fu) : (count_field ? count_field : 8);
	val = cpu->d[reg] & size_mask(size);
	res = do_shift(cpu, type, dir, count, size, val);
	set_dreg(cpu, reg, size, res);
	return 1;
}

static int m68k_fast_jump_target(M68K* cpu, uint16_t op, uint32_t* target) {
	int mode = (op >> 3) & 7;
	int reg = op & 7;

	if (mode == 2) {
		*target = cpu->a[reg];
		return 1;
	}
	if (mode == 5) {
		int16_t disp = (int16_t)fast_fetch16(cpu);

		*target = cpu->a[reg] + (int32_t)disp;
		return 1;
	}
	if (mode == 6) {
		uint16_t ext = fast_fetch16(cpu);
		int32_t idx;
		int32_t disp = (int8_t)(ext & 0xFF);

		if (ext & 0x8000u) {
			idx = (int32_t)cpu->a[(ext >> 12) & 7];
		} else {
			idx = (int32_t)cpu->d[(ext >> 12) & 7];
		}
		if ((ext & 0x0800u) == 0) {
			idx = (int16_t)idx;
		}
		*target = cpu->a[reg] + (uint32_t)(idx + disp);
		return 1;
	}
	if (mode == 7) {
		if (reg == 0) {
			*target = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
			return 1;
		}
		if (reg == 1) {
			*target = fast_fetch32(cpu);
			return 1;
		}
		if (reg == 2) {
			uint32_t base = cpu->pc;
			int16_t disp = (int16_t)fast_fetch16(cpu);

			*target = base + (int32_t)disp;
			return 1;
		}
		if (reg == 3) {
			uint32_t base = cpu->pc;
			uint16_t ext = fast_fetch16(cpu);
			int32_t idx;
			int32_t disp = (int8_t)(ext & 0xFF);

			if (ext & 0x8000u) {
				idx = (int32_t)cpu->a[(ext >> 12) & 7];
			} else {
				idx = (int32_t)cpu->d[(ext >> 12) & 7];
			}
			if ((ext & 0x0800u) == 0) {
				idx = (int16_t)idx;
			}
			*target = base + (uint32_t)(idx + disp);
			return 1;
		}
		return 0;
	}
	return 0;
}

/* Fast-forward the common 68k "main loop waiting on a RAM flag" pattern:
 *   loop:
 *     MOVE.W #imm,SR
 *     JSR    sub
 *     BRA.S  loop
 *   sub:
 *     MOVE.W (addr).W,D0
 *     BEQ    rts
 *     ...
 *   rts:
 *     RTS
 * While the word at addr is zero each iteration only reloads SR/PC/D0 and
 * writes an unchanged return address to the stack, so N iterations can be
 * applied at once (72 cycles each in our cycle accounting). */

/* Fast-forward tight 68k idle loops of the form:
 *   ROL.W (addrA).L
 *   TST.W (addrB).L
 *   BMI.S ...
 *   BRA.S   (back to ROL.W)
 * While bit 15 of addrB stays clear this loop only rotates addrA once per
 * iteration, so we can apply N rotations at once (N modulo 16 matters) and
 * advance the cycle counter exactly, preserving all architectural state. */

/* Fast-forward tight 68k wait loops of the form:
 *   MOVE.L (addr).W, Dn
 *   BEQ.S  back to MOVE.L
 * The operand is read from work RAM, which cannot change within one
 * m68k_run() slice, so repeated iterations have identical register/flag
 * effects and only consume 24 cycles (16 for MOVE.L abs.W, 8 for Bcc.S).
 * This matches the generic dispatcher's instruction-boundary behaviour:
 * if the slice ends after the MOVE.L, PC stops on the branch. */

/* Fast-forward tight 68k wait loops of the form:
 *   loop:
 *     CMP.W/L (addr).W/L, Dn
 *     BEQ.S loop
 * Called after the dispatcher has added 8 cycles for the CMP opcode fetch
 * and advanced PC past it. The operand is read from work RAM, which cannot
 * change within one m68k_run() slice; while it equals Dn the BEQ always loops
 * with identical flags. After the 8-cycle dispatch, a CMP.W (abs.W)
 * completes with 4 more cycles (extension word) and a CMP to an (abs).L
 * operand with 12 more (8 for the long address + 4 for the read, exactly
 * like m68k_fast_alu()); BEQ.S costs 8 cycles. Per-iteration totals are
 * therefore 20 cycles for (abs).W and 28 cycles for (abs).L. */

/* Fast-forward tight 68k polling loops of the form:
 *   TST.B/W (addr).W/L
 *   Bcc.S   back to the TST
 * The loop cannot observe asynchronous changes within one m68k_run slice;
 * while the tested value keeps the branch condition true it always loops.
 * An (abs).W iteration costs 20 cycles as before; an (abs).L iteration
 * costs 28 cycles (TST 8 dispatch + 8 extension + 4 read, branch 8),
 * matching the generic dispatcher's charge for that form, and only whole
 * iterations whose branch still fits the slice budget are charged - the
 * remainder is left to the normal dispatcher so the exit state matches
 * exactly. */

/* Fast-forward tight 68k NOP/DBF delay loops:
 *   NOP
 *   DBF Dn, back to NOP
 * Each taken iteration costs 20 cycles and decrements Dn once. */

/* Fast-forward tight 68k delay loops made of a single self-branching DBF:
 *   loop:
 *     DBF Dn, loop          (displacement -2, target is the DBF itself)
 * DBF never touches the flags and nothing else runs within one m68k_run()
 * slice, so the loop is pure delay: every taken iteration costs 12 cycles
 * (8 dispatch + 4 displacement fetch) and decrements Dn once. The final
 * iteration, which wraps Dn to 0xFFFF and falls through, is left to the
 * normal dispatcher so the exit state matches exactly. */

/* Fast-forward tight CLR.L (An)+ / DBRA loops used to clear large RAM
 * buffers. Each taken iteration costs 16 (CLR) + 12 (DBRA) = 28 cycles. */

/* Fast-forward MOVE.W (An)+, (abs.L) / DBRA loops, typically streaming
 * words from RAM to the VDP data port. 24 + 12 = 36 cycles per iteration. */

/* Fast-forward MOVE.W Dn, (abs.L) / DBRA fill loops (20 + 12 = 32 cycles). */

/* Fast-forward MOVE.W (An)+,Dm / MOVE.W Dm,(abs.L) / DBRA loops used to
 * stream VDP data. 12 + 20 + 12 = 44 cycles per iteration. */

static M68K_NOINLINE int m68k_matches_sched_loop(uint32_t pc) {
	static const uint8_t pattern[104] = {
		0x46, 0xFC, 0x26, 0x00, 0x4A, 0x2D, 0x81, 0x52,
		0x66, 0xEA, 0x12, 0x28, 0x00, 0x00, 0x0C, 0x01,
		0x00, 0x04, 0x64, 0x00, 0x00, 0x10, 0x46, 0xFC,
		0x20, 0x00, 0x41, 0xE8, 0x00, 0x10, 0x51, 0xC8,
		0xFF, 0xE0, 0x60, 0xD0, 0x48, 0x7A, 0xFF, 0xF0,
		0x3F, 0x00, 0x2F, 0x08, 0x2B, 0x4F, 0x81, 0x54,
		0x2B, 0x48, 0x81, 0x58, 0x48, 0x81, 0x22, 0x7B,
		0x10, 0x00, 0x4E, 0xD1, 0x00, 0x00, 0x08, 0xA2,
		0x00, 0x00, 0x08, 0xA8, 0x00, 0x00, 0x08, 0xB8,
		0x2E, 0x6D, 0x81, 0x54, 0x20, 0x5F, 0x30, 0x1F,
		0x4E, 0x75, 0x11, 0x7C, 0x00, 0x08, 0x00, 0x00,
		0x2F, 0x28, 0x00, 0x04, 0x3F, 0x28, 0x00, 0x02,
		0x22, 0x68, 0x00, 0x08, 0x4E, 0x61, 0x4E, 0x73
	};
	const uint8_t* p;

	if ((g_cps1.main_rom == NULL) || ((pc + sizeof(pattern)) > g_cps1.main_rom_size)) {
		return 0;
	}
	p = g_cps1.main_rom;
	for (int i = 0; i < (int)sizeof(pattern); i++) {
		if (p[(pc + (uint32_t)i) ^ 1u] != pattern[i]) {
			return 0;
		}
	}
	if (pc >= 12u) {
		static const uint8_t pre[12] = {
			0x42, 0x2D, 0x81, 0x52, 0x41, 0xED, 0x80, 0x52,
			0x30, 0x3C, 0x00, 0x0F
		};

		for (int i = 0; i < 12; i++) {
			if (p[(pc - 12u + (uint32_t)i) ^ 1u] != pre[i]) {
				return 0;
			}
		}
	}
	return 1;
}

static M68K_NOINLINE void m68k_movem_store_stack(M68K* cpu) {
	uint32_t sp = cpu->a[7];
	uint32_t off = (sp - 60u) & 0xFFFFu;

	if (((off & 1u) == 0u) && ((off + 60u) <= 0x10000u)) {
		uint16_t* dst = (uint16_t*)(void*)(g_cps1.workram + off);

		for (int i = 0; i < 8; i++) {
			uint32_t v = cpu->d[i];

			*dst++ = (uint16_t)(v >> 16);
			*dst++ = (uint16_t)v;
		}
		for (int i = 0; i < 7; i++) {
			uint32_t v = cpu->a[i];

			*dst++ = (uint16_t)(v >> 16);
			*dst++ = (uint16_t)v;
		}
	} else if ((off & 1u) == 0u) {
		uint16_t* dst = (uint16_t*)(void*)(g_cps1.workram + off);

		for (int i = 0; i < 8; i++) {
			uint32_t v = cpu->d[i];

			if (off == 0xFFFEu) {
				*(uint16_t*)(void*)(g_cps1.workram + off) = (uint16_t)(v >> 16);
				off = 0;
				*(uint16_t*)(void*)(g_cps1.workram + off) = (uint16_t)v;
				off += 2;
				dst = (uint16_t*)(void*)(g_cps1.workram + off);
			} else {
				*dst++ = (uint16_t)(v >> 16);
				*dst++ = (uint16_t)v;
				off = (off + 4u) & 0xFFFFu;
			}
		}
		for (int i = 0; i < 7; i++) {
			uint32_t v = cpu->a[i];

			if (off == 0xFFFEu) {
				*(uint16_t*)(void*)(g_cps1.workram + off) = (uint16_t)(v >> 16);
				off = 0;
				*(uint16_t*)(void*)(g_cps1.workram + off) = (uint16_t)v;
				off += 2;
				dst = (uint16_t*)(void*)(g_cps1.workram + off);
			} else {
				*dst++ = (uint16_t)(v >> 16);
				*dst++ = (uint16_t)v;
				off = (off + 4u) & 0xFFFFu;
			}
		}
	} else {
		uint32_t o = off;

		for (int i = 0; i < 8; i++) {
			uint32_t v = cpu->d[i];

			for (int k = 0; k < 4; k++) {
				g_cps1.workram[(o ^ 1u) & 0xFFFFu] = (uint8_t)(v >> (24 - k * 8));
				o = (o + 1u) & 0xFFFFu;
			}
		}
		for (int i = 0; i < 7; i++) {
			uint32_t v = cpu->a[i];

			for (int k = 0; k < 4; k++) {
				g_cps1.workram[(o ^ 1u) & 0xFFFFu] = (uint8_t)(v >> (24 - k * 8));
				o = (o + 1u) & 0xFFFFu;
			}
		}
	}
	cpu->a[7] = sp - 60u;
}

static M68K_NOINLINE void m68k_movem_load_stack(M68K* cpu) {
	uint32_t sp = cpu->a[7];
	uint32_t off = sp & 0xFFFFu;

	if (((off & 1u) == 0u) && ((off + 60u) <= 0x10000u)) {
		const uint16_t* src = (const uint16_t*)(const void*)(g_cps1.workram + off);

		for (int i = 0; i < 8; i++) {
			uint32_t hi = *src++;
			uint32_t lo = *src++;

			cpu->d[i] = (hi << 16) | lo;
		}
		for (int i = 0; i < 7; i++) {
			uint32_t hi = *src++;
			uint32_t lo = *src++;

			cpu->a[i] = (hi << 16) | lo;
		}
	} else if ((off & 1u) == 0u) {
		const uint16_t* src = (const uint16_t*)(const void*)(g_cps1.workram + off);

		for (int i = 0; i < 8; i++) {
			uint32_t hi;
			uint32_t lo;

			if (off == 0xFFFEu) {
				hi = *(const uint16_t*)(const void*)(g_cps1.workram + off);
				off = 0;
				lo = *(const uint16_t*)(const void*)(g_cps1.workram + off);
				off += 2;
				src = (const uint16_t*)(const void*)(g_cps1.workram + off);
			} else {
				hi = *src++;
				lo = *src++;
				off = (off + 4u) & 0xFFFFu;
			}
			cpu->d[i] = (hi << 16) | lo;
		}
		for (int i = 0; i < 7; i++) {
			uint32_t hi;
			uint32_t lo;

			if (off == 0xFFFEu) {
				hi = *(const uint16_t*)(const void*)(g_cps1.workram + off);
				off = 0;
				lo = *(const uint16_t*)(const void*)(g_cps1.workram + off);
				off += 2;
				src = (const uint16_t*)(const void*)(g_cps1.workram + off);
			} else {
				hi = *src++;
				lo = *src++;
				off = (off + 4u) & 0xFFFFu;
			}
			cpu->a[i] = (hi << 16) | lo;
		}
	} else {
		uint32_t o = off;

		for (int i = 0; i < 8; i++) {
			uint32_t v = 0;

			for (int k = 0; k < 4; k++) {
				v = (v << 8) | g_cps1.workram[(o ^ 1u) & 0xFFFFu];
				o = (o + 1u) & 0xFFFFu;
			}
			cpu->d[i] = v;
		}
		for (int i = 0; i < 7; i++) {
			uint32_t v = 0;

			for (int k = 0; k < 4; k++) {
				v = (v << 8) | g_cps1.workram[(o ^ 1u) & 0xFFFFu];
				o = (o + 1u) & 0xFFFFu;
			}
			cpu->a[i] = v;
		}
	}
	cpu->a[7] = sp + 60u;
}

/* Batches whole idle task-slot iterations and the common state-4 resume path
 * when execution reaches the scheduler loop head. */
static M68K_NOINLINE int m68k_try_sched_bulk(M68K* cpu, int max_cycles) {
	uint32_t a0;
	uint32_t flag_addr;
	uint32_t d0;
	int max_whole;
	int count;
	int progress = 0;
	uint8_t last_state = 0;

	if ((m68k_sched_loop_pc == 0) || (cpu->pc != m68k_sched_loop_pc) || ((cpu->sr & SR_S) == 0)) {
		return 0;
	}
	flag_addr = (cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8152) & 0xFFFFFFu;
	if (flag_addr < 0xFF0000u) {
		return 0;
	}
	if (g_cps1.workram[(flag_addr ^ 1u) & 0xFFFFu] != 0) {
		return 0;
	}
	a0 = cpu->a[0];
	d0 = cpu->d[0] & 0xFFFFu;
	max_whole = (max_cycles - cpu->cycles) / 112;
	if (max_whole > (int)d0) {
		max_whole = (int)d0;
	}
	count = 0;
	while (count < max_whole) {
		uint32_t addr = (a0 + (uint32_t)count * 16u) & 0xFFFFFFu;
		uint8_t state;

		if (addr < 0xFF0000u) {
			break;
		}
		state = g_cps1.workram[(addr ^ 1u) & 0xFFFFu];
		if (state >= 4u) {
			break;
		}
		last_state = state;
		count++;
	}
	if (count > 0) {
		cpu->d[1] = (cpu->d[1] & 0xFFFFFF00u) | (uint32_t)last_state;
		cpu->a[0] = a0 + (uint32_t)count * 16u;
		cpu->d[0] = (cpu->d[0] & 0xFFFF0000u) | (uint16_t)(d0 - (uint32_t)count);
		cpu->sr = 0x2000u;
		cpu->cycles += count * 112;
		progress = 1;
	}

	if (cpu->cycles < max_cycles) {
		uint32_t next_addr = a0 + (uint32_t)count * 16u;
		uint32_t next24 = next_addr & 0xFFFFFFu;

		if (next24 >= 0xFF0000u) {
			uint8_t state = g_cps1.workram[(next24 ^ 1u) & 0xFFFFu];

			if ((state < 4u) || (state == 4u)) {
				uint32_t base_pc = m68k_sched_loop_pc;

				/* Execute the exact instruction prefix up to the slice boundary. */
				cpu->cycles += 12;
				cpu->sr = 0x2600u;
				cpu->pc = base_pc + 4u;
				progress = 1;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				cpu->cycles += 16;
				cpu->sr = 0x2604u;
				cpu->pc = base_pc + 8u;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				cpu->cycles += 8;
				cpu->pc = base_pc + 10u;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				cpu->cycles += 16;
				cpu->d[1] = (cpu->d[1] & 0xFFFFFF00u) | (uint32_t)state;
				cpu->sr = 0x2600u | ((state == 0) ? FLAG_Z : 0u) | (((state & 0x80u) != 0) ? FLAG_N : 0u);
				cpu->pc = base_pc + 14u;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				cpu->cycles += 12;
				cpu->sr = (state == 4u) ? (0x2600u | FLAG_Z) : (0x2600u | FLAG_N | FLAG_C);
				cpu->pc = base_pc + 18u;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				cpu->cycles += 12;
				cpu->pc = (state == 4u) ? (base_pc + 0x24u) : (base_pc + 22u);
				if (cpu->cycles >= max_cycles) {
					return progress;
				}

				if (state == 4u) {
					/* PEA 0x866(PC); MOVE.W D0,-(A7); MOVE.L A0,-(A7); save scheduler state. */
					uint32_t sp = cpu->a[7] - 4u;

					cpu->cycles += 12;
					cpu->a[7] = sp;
					md_write32(sp, base_pc + 0x16u);
					cpu->pc = base_pc + 0x28u;
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t val = cpu->d[0] & 0xFFFFu;

						cpu->cycles += 12;
						sp = cpu->a[7] - 2u;
						cpu->a[7] = sp;
						md_write16(sp, (uint16_t)val);
						set_logic_flags(cpu, val, 1);
						cpu->pc = base_pc + 0x2Au;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t val = cpu->a[0];

						cpu->cycles += 12;
						sp = cpu->a[7] - 4u;
						cpu->a[7] = sp;
						md_write32(sp, val);
						set_logic_flags(cpu, val, 2);
						cpu->pc = base_pc + 0x2Cu;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t addr = cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8154;
						uint32_t val = cpu->a[7];

						cpu->cycles += 16;
						md_write32(addr, val);
						set_logic_flags(cpu, val, 2);
						cpu->pc = base_pc + 0x30u;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t addr = cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8158;
						uint32_t val = cpu->a[0];

						cpu->cycles += 16;
						md_write32(addr, val);
						set_logic_flags(cpu, val, 2);
						cpu->pc = base_pc + 0x34u;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t v = (uint32_t)(int32_t)(int8_t)cpu->d[1];

						cpu->cycles += 8;
						set_dreg(cpu, 1, 1, v);
						set_logic_flags(cpu, v, 1);
						cpu->pc = base_pc + 0x36u;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t base = base_pc + 0x38u;
						int32_t idx = (int16_t)(cpu->d[1] & 0xFFFFu);
						uint32_t addr = base + (uint32_t)idx;

						cpu->cycles += 16;
						cpu->a[1] = md_read32(addr);
						cpu->pc = base_pc + 0x3Au;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					cpu->cycles += 8;
					cpu->pc = cpu->a[1];
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					if (cpu->pc != (base_pc + 0x52u)) {
						return progress;
					}
					/* Task resume handler at 0x8A2. */
					cpu->cycles += 20;
					md_write8(cpu->a[0], 8);
					set_logic_flags(cpu, 8, 0);
					cpu->pc = base_pc + 0x58u;
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t val = md_read32(cpu->a[0] + 4u);
						uint32_t sp = cpu->a[7] - 4u;

						cpu->cycles += 20;
						cpu->a[7] = sp;
						md_write32(sp, val);
						set_logic_flags(cpu, val, 2);
						cpu->pc = base_pc + 0x5Cu;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					{
						uint32_t val = md_read16(cpu->a[0] + 2u);
						uint32_t sp = cpu->a[7] - 2u;

						cpu->cycles += 20;
						cpu->a[7] = sp;
						md_write16(sp, (uint16_t)val);
						set_logic_flags(cpu, val, 1);
						cpu->pc = base_pc + 0x60u;
					}
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					cpu->cycles += 16;
					cpu->a[1] = md_read32(cpu->a[0] + 8u);
					cpu->pc = base_pc + 0x64u;
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					cpu->cycles += 8;
					cpu->usp = cpu->a[1];
					cpu->pc = base_pc + 0x66u;
					if (cpu->cycles >= max_cycles) {
						return progress;
					}
					cpu->cycles += 8;
					m68k_rte(cpu);
					return progress;
				}

				cpu->cycles += 12;
				cpu->sr = 0x2000u;
				cpu->pc = base_pc + 26u;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				cpu->cycles += 12;
				cpu->a[0] = next_addr + 16u;
				cpu->pc = base_pc + 30u;
				if (cpu->cycles >= max_cycles) {
					return progress;
				}
				{
					uint16_t val = (uint16_t)(cpu->d[0] - 1u);

					cpu->d[0] = (cpu->d[0] & 0xFFFF0000u) | val;
					cpu->cycles += 12;
					cpu->pc = (val != 0xFFFFu) ? base_pc : (base_pc + 0x22u);
				}
				return progress;
			}
		}
	}
	if (count > 0) {
		cpu->pc = m68k_sched_loop_pc;
	}
	return progress;
}

/* Executes the verified CPS1 task scheduler/context-switch code directly
 * while preserving instruction boundaries, cycle accounting and stack state.
 * Stops when the sequence branches outside the verified region or when the
 * current m68k_run() slice budget is reached. */
static M68K_NOINLINE int m68k_fast_sched_run(M68K* cpu, int max_cycles) {
	uint32_t base = m68k_sched_loop_pc;
	int progressed = 0;

	if (base == 0) {
		return 0;
	}
	while (cpu->cycles < max_cycles) {
		int32_t off;
		uint32_t sp;
		uint32_t val;

		{
			int32_t soff = (int32_t)cpu->pc - (int32_t)base;

			if ((soff < -0x0C) || (soff >= 0x68)) {
				break;
			}
			off = soff;
		}
		if (off == 0) {
			if (m68k_try_sched_bulk(cpu, max_cycles)) {
				progressed = 1;
				continue;
			}
		}
		switch (off) {
			case -0x0C: { /* CLR.B -$7eae(A5) */
				uint32_t addr = cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8152;

				(void)md_read8(addr);
				md_write8(addr, 0);
				cpu->sr = (cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C)) | FLAG_Z;
				cpu->cycles += 20;
				cpu->pc = base - 0x08u;
				break;
			}
			case -0x08: /* LEA -$7fae(A5),A0 */
				cpu->a[0] = cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8052;
				cpu->cycles += 12;
				cpu->pc = base - 0x04u;
				break;
			case -0x04: /* MOVE.W #$F,D0 */
				cpu->d[0] = (cpu->d[0] & 0xFFFF0000u) | 0x000Fu;
				set_logic_flags(cpu, 0x0Fu, 1);
				cpu->cycles += 12;
				cpu->pc = base;
				break;
			case 0x00: /* MOVE.W #$2600,SR */
				if (((cpu->sr ^ 0x2600u) & SR_S) != 0) {
					m68k_swap_stacks(cpu);
				}
				cpu->sr = 0x2600u;
				cpu->cycles += 12;
				cpu->pc = base + 0x04u;
				break;
			case 0x04: { /* TST.B -$7eae(A5) */
				uint8_t b = md_read8(cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8152);
				uint32_t sr = cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C);

				if ((b & 0x80u) != 0) {
					sr |= FLAG_N;
				}
				if (b == 0) {
					sr |= FLAG_Z;
				}
				cpu->sr = sr;
				cpu->cycles += 16;
				cpu->pc = base + 0x08u;
				break;
			}
			case 0x08: /* BNE.S $844 */
				cpu->cycles += 8;
				if (m68k_cond_fast(cpu, 6)) {
					cpu->pc = base - 0x0Cu;
				} else {
					cpu->pc = base + 0x0Au;
				}
				break;
			case 0x0A: /* MOVE.B (A0),D1 */
				val = md_read8(cpu->a[0]);
				cpu->d[1] = (cpu->d[1] & 0xFFFFFF00u) | (val & 0xFFu);
				set_logic_flags(cpu, val, 0);
				cpu->cycles += 16;
				cpu->pc = base + 0x0Eu;
				break;
			case 0x0E: /* CMPI.B #$4,D1 */
				cmp_flags(cpu, cpu->d[1] & 0xFFu, 4, 0);
				cpu->cycles += 12;
				cpu->pc = base + 0x12u;
				break;
			case 0x12: /* BCC.W $874 */
				cpu->cycles += 12;
				if (m68k_cond_fast(cpu, 4)) {
					cpu->pc = base + 0x24u;
				} else {
					cpu->pc = base + 0x16u;
				}
				break;
			case 0x16: /* MOVE.W #$2000,SR */
				if (((cpu->sr ^ 0x2000u) & SR_S) != 0) {
					m68k_swap_stacks(cpu);
				}
				cpu->sr = 0x2000u;
				cpu->cycles += 12;
				cpu->pc = base + 0x1Au;
				break;
			case 0x1A: /* LEA $10(A0),A0 */
				cpu->a[0] += 16u;
				cpu->cycles += 12;
				cpu->pc = base + 0x1Eu;
				break;
			case 0x1E: { /* DBRA D0,$850 */
				uint16_t d0v = (uint16_t)(cpu->d[0] - 1u);

				cpu->d[0] = (cpu->d[0] & 0xFFFF0000u) | d0v;
				cpu->cycles += 12;
				cpu->pc = (d0v != 0xFFFFu) ? base : (base + 0x22u);
				break;
			}
			case 0x22: /* BRA.S $844 */
				cpu->cycles += 8;
				cpu->pc = base - 0x0Cu;
				break;
			case 0x24: { /* PEA $866(PC) */
				sp = cpu->a[7] - 4u;
				cpu->a[7] = sp;
				md_write32(sp, base + 0x16u);
				cpu->cycles += 12;
				cpu->pc = base + 0x28u;
				break;
			}
			case 0x28: /* MOVE.W D0,-(A7) */
				val = cpu->d[0] & 0xFFFFu;
				sp = cpu->a[7] - 2u;
				cpu->a[7] = sp;
				md_write16(sp, (uint16_t)val);
				set_logic_flags(cpu, val, 1);
				cpu->cycles += 12;
				cpu->pc = base + 0x2Au;
				break;
			case 0x2A: /* MOVE.L A0,-(A7) */
				val = cpu->a[0];
				sp = cpu->a[7] - 4u;
				cpu->a[7] = sp;
				md_write32(sp, val);
				set_logic_flags(cpu, val, 2);
				cpu->cycles += 12;
				cpu->pc = base + 0x2Cu;
				break;
			case 0x2C: /* MOVE.L A7,-$7eac(A5) */
				val = cpu->a[7];
				md_write32(cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8154, val);
				set_logic_flags(cpu, val, 2);
				cpu->cycles += 16;
				cpu->pc = base + 0x30u;
				break;
			case 0x30: /* MOVE.L A0,-$7ea8(A5) */
				val = cpu->a[0];
				md_write32(cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8158, val);
				set_logic_flags(cpu, val, 2);
				cpu->cycles += 16;
				cpu->pc = base + 0x34u;
				break;
			case 0x34: /* EXT.W D1 */
				val = (uint32_t)(int32_t)(int8_t)cpu->d[1];
				set_dreg(cpu, 1, 1, val);
				set_logic_flags(cpu, val, 1);
				cpu->cycles += 8;
				cpu->pc = base + 0x36u;
				break;
			case 0x36: /* MOVEA.L $888(PC,D1.W),A1 */
				cpu->a[1] = md_read32((base + 0x38u) + (uint32_t)(int32_t)(int16_t)(cpu->d[1] & 0xFFFFu));
				cpu->cycles += 16;
				cpu->pc = base + 0x3Au;
				break;
			case 0x3A: /* JMP (A1) */
				cpu->pc = cpu->a[1];
				cpu->cycles += 8;
				break;
			case 0x52: /* MOVE.B #$8,(A0) */
				md_write8(cpu->a[0], 8);
				set_logic_flags(cpu, 8, 0);
				cpu->cycles += 20;
				cpu->pc = base + 0x58u;
				break;
			case 0x58: /* MOVE.L $4(A0),-(A7) */
				val = md_read32(cpu->a[0] + 4u);
				sp = cpu->a[7] - 4u;
				cpu->a[7] = sp;
				md_write32(sp, val);
				set_logic_flags(cpu, val, 2);
				cpu->cycles += 20;
				cpu->pc = base + 0x5Cu;
				break;
			case 0x5C: /* MOVE.W $2(A0),-(A7) */
				val = md_read16(cpu->a[0] + 2u);
				sp = cpu->a[7] - 2u;
				cpu->a[7] = sp;
				md_write16(sp, (uint16_t)val);
				set_logic_flags(cpu, val, 1);
				cpu->cycles += 20;
				cpu->pc = base + 0x60u;
				break;
			case 0x60: /* MOVEA.L $8(A0),A1 */
				cpu->a[1] = md_read32(cpu->a[0] + 8u);
				cpu->cycles += 16;
				cpu->pc = base + 0x64u;
				break;
			case 0x64: /* MOVE A1,USP */
				cpu->usp = cpu->a[1];
				cpu->cycles += 8;
				cpu->pc = base + 0x66u;
				break;
			case 0x48: /* MOVEA.L -$7eac(A5),A7 */
				cpu->a[7] = md_read32(cpu->a[5] + (uint32_t)(int32_t)(int16_t)0x8154);
				cpu->cycles += 16;
				cpu->pc = base + 0x4Cu;
				break;
			case 0x4C: /* MOVEA.L (A7)+,A0 */
				val = md_read32(cpu->a[7]);
				cpu->a[7] += 4u;
				cpu->a[0] = val;
				cpu->cycles += 12;
				cpu->pc = base + 0x4Eu;
				break;
			case 0x4E: /* MOVE.W (A7)+,D0 */
				val = md_read16(cpu->a[7]);
				cpu->a[7] += 2u;
				set_dreg(cpu, 0, 1, val);
				set_logic_flags(cpu, val, 1);
				cpu->cycles += 12;
				cpu->pc = base + 0x50u;
				break;
			case 0x50: { /* RTS */
				uint32_t spv = cpu->a[7];

				cpu->a[7] = spv + 4u;
				cpu->pc = md_read32(spv);
				cpu->cycles += 8;
				break;
			}
			case 0x66: /* RTE */
				cpu->cycles += 8;
				m68k_rte(cpu);
				break;
			default:
				return progressed;
		}
		progressed = 1;
	}
	return progressed;
}

/* Fast-forward the compact sprite-list builder loop at the common
 * MOVE.L (A5)+,D6 / ADD.W D5,D6 / MOVE.W D6,(A2) / ADDQ.W #6,A2 /
 * SWAP D6 / ADD.W D4,D6 / MOVE.W D6,(A2)+ / DBRA D7,loop sequence. */

/* Fast-forward MOVE.W (An)+,Dm / ADD.W (abs.L),Dm / MOVE.W Dm,(Ak)+ /
 * DBRA loops (12 + 20 + 12 + 12 = 56 cycles per taken iteration). */

/* Fast-forward MOVE.L #imm, d16(An) / DBRA loops (24 + 12 = 36 cycles). */

/* After one MOVE.B has been executed, run consecutive copies of the same
 * MOVE.B opcode (unrolled block copies/fills) until the opcode changes or
 * the slice budget is exhausted. Only postincrement-to-(A1)+ forms are
 * considered here. */

/* Fast-forward the token-decode prefix of the MK3 decompressor:
 *   MOVE.B (A0)+,D0 / BPL / ... table dispatch through A4/A5/A6 or A3.
 * The instruction sequence is verified byte-for-byte before use. */

/* Fast-forward MK3's controller/multitap probe routine at 0xCE10. The
 * routine is straight-line 68k I/O code around the controller ports and
 * the Z80 bus request register; emulate it directly when the current PC
 * matches the verified code sequence. */

/* Fast-forward the MK3 sprite-script list builder loop. The hot loop walks
 * packed script bytes, updates two output streams (A5 words and A2 records),
 * and runs ~60 68k instructions per emitted record. The code sequence is
 * matched against a signature before use, so this is safe for other code. */

void cps1_m68k_run(int max_cycles) {
	M68K* cpu = &g_cps1.cpu;
	cpu->cycles = 0;

	if (cpu->halted) {
		return;
	}
	if (cpu->stopped && !(cpu->pending_irq > ((cpu->sr >> 8) & 7))) {
		cpu->cycles = max_cycles;
		return;
	}
	{
		int pending_irq = cpu->pending_irq;

		while (cpu->cycles < max_cycles) {
			if (pending_irq && (pending_irq > ((cpu->sr >> 8) & 7))) {
				int level = pending_irq;
				uint32_t old_sr = cpu->sr;

				cpu->pending_irq = 0;
				pending_irq = 0;
				cpu->stopped = 0;
				if ((cpu->sr & SR_S) == 0) {
					m68k_swap_stacks(cpu);
				}
				cpu->sr = (cpu->sr & ~0x0700u) | ((uint32_t)level << 8) | SR_S;
				cpu->sr &= ~SR_T;
				push32(cpu, cpu->pc);
				push16(cpu, (uint16_t)old_sr);
				cpu->pc = md_read32((uint32_t)(24 + level) * 4);
				cpu->cycles += 40;
				continue;
			}
			if (cpu->stopped) {
				cpu->cycles = max_cycles;
				break;
			}
			if ((pending_irq == 0) && (m68k_sched_loop_pc != 0)) {
				int32_t sched_off = (int32_t)cpu->pc - (int32_t)m68k_sched_loop_pc;

				if ((sched_off >= -0x0C) && (sched_off < 0x68)) {
					if (m68k_fast_sched_run(cpu, max_cycles)) {
						continue;
					}
				}
			}
			{
				uint32_t op_pc = cpu->pc;
				uint32_t faddr = op_pc & 0xFFFFFFu;
				uint32_t line;
				uint16_t op;

				(void)faddr;
				if ((op_pc < m68k_fast_rom_limit) && ((op_pc & 1u) == 0u)) {
					op = *(const uint16_t*)(const void*)(m68k_fast_rom + op_pc);
				} else {
					op = md_read16(op_pc);
				}
				line = (op >> 12) & 0xF;
				switch (line) {
					case 0x1:
						cpu->cycles += 8;
						cpu->pc += 2;
						goto do_move;
					case 0x2:
						if ((op == 0x2410u) && (m68k_test_loop_count != 0)) {
							for (int k = 0; k < m68k_test_loop_count; k++) {
								if ((op_pc == m68k_test_loop_pcs[k]) && m68k_fast_test_loop(cpu, max_cycles)) {
									goto next_cycle;
								}
							}
						}
						cpu->cycles += 8;
						cpu->pc += 2;
						goto do_move;
					case 0x3:
						if ((op == 0x30C0u) && (op_pc == m68k_fill_loop_pc) && (m68k_fill_loop_pc != 0u)) {
							if (m68k_fast_fill_loop(cpu, max_cycles)) {
								continue;
							}
						}
						cpu->cycles += 8;
						cpu->pc += 2;
						goto do_move;

					case 0x0:
						cpu->cycles += 8;
						cpu->pc += 2;
						if ((op & 0xFFF8u) == 0x0C00u) {
							/* CMPI.B #imm,Dn */
							uint32_t imm = fast_fetch16(cpu) & 0xFFu;
							uint32_t dst = cpu->d[op & 7] & 0xFFu;

							cmp_flags(cpu, dst, imm, 0);
						} else if (op & 0x0100u) {
							if (((op & 0x0038u) != 0x0008u) && m68k_fast_bit(cpu, op, 1)) {
								break;
							}
							exec_op(cpu, op, op_pc);
						} else if ((op & 0xFE00u) == 0x0800u) {
							if (!m68k_fast_bit(cpu, op, 0)) {
								exec_op(cpu, op, op_pc);
							}
						} else if (!m68k_fast_imm(cpu, op)) {
							exec_op(cpu, op, op_pc);
						}
						break;
					case 0x4:
						cpu->cycles += 8;
						cpu->pc += 2;
						if ((op & 0xFFF8u) == 0x4A28u) {
							/* TST.B d16(An) */
							uint32_t addr = cpu->a[op & 7] + (int32_t)(int16_t)fast_fetch16(cpu);
							uint8_t val;

							cpu->cycles += 4;
							val = md_read8(addr);
							cpu->sr = (cpu->sr & ~(FLAG_N | FLAG_Z | FLAG_V | FLAG_C)) | m68k_tst_flags8[val];
						} else if (op == 0x4E75u) {
							uint32_t sp = cpu->a[7];

							cpu->a[7] = sp + 4;
							cpu->pc = md_read32(sp);
						} else if ((op & 0xFFF0u) == 0x4E40u) {
							if ((op == 0x4E44u) && (m68k_trap4_handler_pc != 0u) && ((max_cycles - cpu->cycles) > 100)) {
								uint32_t old_sr = cpu->sr;

								if ((old_sr & SR_S) == 0) {
									m68k_swap_stacks(cpu);
								}
								cpu->sr = (old_sr | SR_S) & ~SR_T;
								push32(cpu, cpu->pc);
								push16(cpu, (uint16_t)old_sr);
								m68k_fast_trap4_handler(cpu);
							} else {
								m68k_exception(cpu, 32 + (int)(op & 0xFu));
								if ((op == 0x4E44u) && (cpu->pc == m68k_trap4_handler_pc) && ((max_cycles - cpu->cycles) > 100)) {
									m68k_fast_trap4_handler(cpu);
								}
							}
						} else if ((op == 0x48E7u) && (md_read16(cpu->pc) == 0xFFFEu) && m68k_workram_range(cpu->a[7] - 60u, 60u)) {
							(void)fast_fetch16(cpu);
							m68k_movem_store_stack(cpu);
						} else if ((op == 0x4CDFu) && (md_read16(cpu->pc) == 0x7FFFu) && m68k_workram_range(cpu->a[7], 60u)) {
							(void)fast_fetch16(cpu);
							m68k_movem_load_stack(cpu);
						} else if ((op & 0xFFF0u) == 0x4E60u) {
							if ((op & 8u) != 0) {
								cpu->a[op & 7] = cpu->usp;
							} else {
								cpu->usp = cpu->a[op & 7];
							}
						} else if ((op & 0xF1F8u) == 0x41E8u) {
							/* LEA d16(An),Am */
							int an = (op >> 9) & 7;
							int reg = op & 7;

							cpu->a[an] = cpu->a[reg] + (int32_t)(int16_t)fast_fetch16(cpu);
						} else if (op == 0x4EB9u) {
							uint32_t target = fast_fetch32(cpu);
							uint32_t sp = cpu->a[7] - 4;

							cpu->a[7] = sp;
							md_write32(sp, cpu->pc);
							cpu->pc = target;
						} else if (op == 0x4EBAu) {
							uint32_t base = cpu->pc;
							int16_t disp = (int16_t)fast_fetch16(cpu);
							uint32_t sp = cpu->a[7] - 4;

							cpu->a[7] = sp;
							md_write32(sp, cpu->pc);
							cpu->pc = base + (int32_t)disp;
						} else if ((op & 0xFFF8u) == 0x4ED0u) {
							cpu->pc = cpu->a[op & 7];
						} else if ((op & 0xFFC0u) == 0x4E80u) {
							uint32_t target;

							if (m68k_fast_jump_target(cpu, op, &target)) {
								uint32_t sp = cpu->a[7] - 4;

								cpu->a[7] = sp;
								md_write32(sp, cpu->pc);
								cpu->pc = target;
							} else {
								exec_op(cpu, op, op_pc);
							}
						} else if ((op & 0xFFC0u) == 0x4EC0u) {
							uint32_t target;

							if (m68k_fast_jump_target(cpu, op, &target)) {
								cpu->pc = target;
							} else {
								exec_op(cpu, op, op_pc);
							}
						} else if ((op & 0xFF00u) == 0x4A00u) {
							if (!m68k_fast_tst(cpu, op)) {
								exec_op(cpu, op, op_pc);
							}
						} else if (op == 0x46FCu) {
							/* MOVE.W #imm,SR: hot in games whose main loop enables IRQs */
							if ((m68k_sched_loop_pc == 0) && m68k_matches_sched_loop(op_pc)) {
								m68k_sched_loop_pc = op_pc;
							}
							m68k_set_sr(cpu, fast_fetch16(cpu));
						} else if (op == 0x4E73u) {
							m68k_rte(cpu);
						} else if (op == 0x487Au) {
							uint32_t base = cpu->pc;
							int16_t disp = (int16_t)fast_fetch16(cpu);
							uint32_t sp = cpu->a[7] - 4;

							cpu->a[7] = sp;
							md_write32(sp, base + (int32_t)disp);
						} else if ((op == 0x4E71u) || (op == 0x4E70u)) {
							/* NOP / RESET */
						} else if (op == 0x44FCu) {
							/* MOVE.W #imm,CCR */
							uint16_t v = fast_fetch16(cpu);

							cpu->sr = (cpu->sr & 0xFF00u) | (v & 0x001Fu);
						} else if ((op & 0xFFF8u) == 0x4840u) {
							int reg = op & 7;
							uint32_t v = cpu->d[reg];

							cpu->d[reg] = (v >> 16) | (v << 16);
							set_logic_flags(cpu, cpu->d[reg], 2);
						} else if (((op & 0xFB80u) == 0x4880u) && ((op & 0xFFF8u) != 0x4880u) && ((op & 0xFFF8u) != 0x48C0u)) {
							do_movem(cpu, op);
						} else if ((op & 0xF1C0u) == 0x41C0u) {
							if (!m68k_fast_lea(cpu, op)) {
								exec_op(cpu, op, op_pc);
							}
						} else if ((op & 0xF900u) == 0x4000u) {
							if (!m68k_fast_unary_dn(cpu, op) && !(((op & 0xFF00u) == 0x4200u) && m68k_fast_clr(cpu, op))) {
								exec_op(cpu, op, op_pc);
							}
						} else if ((op & 0xFFF8u) == 0x4880u) {
							int reg = op & 7;
							uint32_t v = (uint32_t)(int32_t)(int8_t)cpu->d[reg];

							set_dreg(cpu, reg, 1, v);
							set_logic_flags(cpu, v, 1);
						} else if ((op & 0xFFF8u) == 0x48C0u) {
							int reg = op & 7;
							uint32_t v = (uint32_t)(int32_t)(int16_t)cpu->d[reg];

							set_dreg(cpu, reg, 2, v);
							set_logic_flags(cpu, v, 2);
						} else if (op == 0x4E72u) {
							uint16_t sr = fast_fetch16(cpu);

							m68k_set_sr(cpu, sr);
							cpu->stopped = 1;
						} else {
							exec_op(cpu, op, op_pc);
						}
						break;
					case 0x5:
						cpu->cycles += 8;
						cpu->pc += 2;
						if ((op & 0xFFF8u) == 0x51C8u) {
							/* DBRA Dn,disp16 */
							uint32_t base = cpu->pc;
							int16_t disp = (int16_t)md_read16(base);
							int reg = op & 7;
							uint16_t val = (uint16_t)(cpu->d[reg] - 1u);

							cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | val;
							cpu->cycles += 4;
							cpu->pc = (val != 0xFFFFu) ? (base + (int32_t)disp) : (base + 2);
						} else if ((op & 0xF0F8u) == 0x50C8u) {
							int cc = (op >> 8) & 0xF;
							int reg = op & 7;
							uint32_t base = cpu->pc;
							int16_t disp = (int16_t)md_read16(base);

							cpu->pc = base + 2;
							cpu->cycles += 4;
							if (!m68k_cond_fast(cpu, cc)) {
								uint16_t val = (uint16_t)(cpu->d[reg] - 1u);

								cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | val;
								if (val != 0xFFFFu) {
									cpu->pc = base + (int32_t)disp;
								}
							}
						} else if ((op & 0x00C0u) == 0x00C0u) {
							if (!m68k_fast_scc(cpu, op)) {
								exec_op(cpu, op, op_pc);
							}
						} else if (!m68k_fast_addq(cpu, op)) {
							exec_op(cpu, op, op_pc);
						}
						break;
					case 0x6: {
						cpu->cycles += 8;
						cpu->pc += 2;
						int cc = (op >> 8) & 0xF;
						uint8_t disp8 = (uint8_t)(op & 0xFFu);

						if (disp8 != 0) {
							if (cc == 1) {
								uint32_t ret_pc = cpu->pc;
								uint32_t sp = cpu->a[7] - 4;

								cpu->a[7] = sp;
								md_write32(sp, ret_pc);
								cpu->pc = ret_pc + (int32_t)(int8_t)disp8;
							} else if (m68k_cond_fast(cpu, cc)) {
								cpu->pc += (int32_t)(int8_t)disp8;
							}
						} else if (cc == 1) {
							uint32_t base = cpu->pc;
							int16_t disp = (int16_t)fast_fetch16(cpu);
							uint32_t sp = cpu->a[7] - 4;

							cpu->a[7] = sp;
							md_write32(sp, cpu->pc);
							cpu->pc = base + (int32_t)disp;
						} else {
							uint32_t base = cpu->pc;
							int16_t disp = (int16_t)fast_fetch16(cpu);

							if (m68k_cond_fast(cpu, cc)) {
								cpu->pc = base + (uint32_t)(int32_t)disp;
							}
						}
						break;
					}
					case 0x7:
						cpu->cycles += 8;
						cpu->pc += 2;
						if (!(op & 0x0100u)) {
							int reg = (op >> 9) & 7;
							uint32_t val = (uint32_t)(int32_t)(int8_t)(op & 0xFFu);

							cpu->d[reg] = val;
							set_logic_flags(cpu, val, 2);
						} else {
							exec_op(cpu, op, op_pc);
						}
						break;
					case 0x8:
					case 0x9:
					case 0xC:
					case 0xD:
						cpu->cycles += 8;
						cpu->pc += 2;
						goto do_alu;
					case 0xB:
						cpu->cycles += 8;
						cpu->pc += 2;
						goto do_alu;
					case 0xE:
						cpu->cycles += 8;
						cpu->pc += 2;
						if (!m68k_fast_shift_dn(cpu, op)) {
							exec_op(cpu, op, op_pc);
						}
						break;
					default:
						cpu->cycles += 8;
						cpu->pc += 2;
						exec_op(cpu, op, op_pc);
						break;
				}
				if (cpu->fault) {
					break;
				}
				continue;
			do_move:
				if (!m68k_fast_move(cpu, op)) {
					exec_op(cpu, op, op_pc);
				}
				if (cpu->fault) {
					break;
				}
				continue;
			do_alu:
				if (!m68k_fast_alu(cpu, op)) {
					exec_op(cpu, op, op_pc);
				}
				if (cpu->fault) {
					break;
				}
			next_cycle:
				continue;
			}
		}
	}
}
