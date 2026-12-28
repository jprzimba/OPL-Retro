#include "cps1.h"
#include "qsound.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__)
	#define CPS_ALWAYS_INLINE __attribute__((always_inline)) inline
	#define CPS_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
	#define CPS_ALWAYS_INLINE __forceinline
	#define CPS_NOINLINE __declspec(noinline)
#else
	#define CPS_ALWAYS_INLINE inline
	#define CPS_NOINLINE
#endif

#if defined(__mips__)
	#define CPS_Z80_SPLIT CPS_NOINLINE
#else
	#define CPS_Z80_SPLIT CPS_ALWAYS_INLINE
#endif

/* QSound DSP runs at 60 MHz / 2 / 1248 = 24038.46 Hz. The Z80 runs at 8 MHz
 * and gets 512 cycles for every 768 cycles of the 12 MHz 68000, i.e. 134144
 * cycles per video frame. One QSound sample is generated every 1664/5 Z80
 * cycles, so the exact 68k/QSound timing is preserved across frames. */
#define CPS1_AUDIO_RING_SIZE 2048
#define CPS1_AUDIO_RING_MASK (CPS1_AUDIO_RING_SIZE - 1)
#define CPS1_QSOUND_SAMPLE_UNITS 1664
#define CPS1_QSOUND_CYCLES_UNITS 5
#define CPS1_Z80_IRQ_PERIOD 32000
#define CPS1_AUDIO_RESAMPLE_STEP ((uint32_t)(((uint64_t)60000000u << 32) / ((uint64_t)2496u * 48000u)))

static QSound qsound;
static uint8_t z80_page_unmapped[4096];
static uint8_t z80_page_ff[4096];
static uint8_t z80_page_sink[4096];
static int16_t qsound_ring_l[CPS1_AUDIO_RING_SIZE];
static int16_t qsound_ring_r[CPS1_AUDIO_RING_SIZE];
static int qsound_ring_head;
static int qsound_ring_tail;
static int qsound_ring_count;
static int16_t qsound_prev_l;
static int16_t qsound_prev_r;
static int16_t qsound_next_l;
static int16_t qsound_next_r;
static int qsound_have_resampler;
static uint32_t qsound_resample_frac;
static int qsound_sample_accum;
static int qsound_irq_accum;
static int qsound_z80_bank;
static int z80_wait_loop_ready;
static int z80_cmd_loop_ready;
static int z80_ready_wait_ready;
static int z80_shl_loop_ready;
static int z80_mul_table_ready;

/* QSound DSP output generation is batched once per video frame. During the
 * Z80 run only the lightweight chip control state machine and a register-write
 * event log are updated; this keeps the Z80 and DSP hot loops from evicting
 * each other from the EE instruction cache. */
typedef struct
{
	uint16_t state;
	uint16_t next_state;
	uint16_t data_latch;
	int state_counter;
	int ready_flag;
} QSoundControl;

typedef struct
{
	uint16_t sample_pos;
	uint8_t offset;
	uint8_t data;
} QSoundEvent;

#define QSOUND_EVENT_MAX 2048
static QSoundControl qsound_control;
static QSoundEvent qsound_events[QSOUND_EVENT_MAX];
static int qsound_event_count;
static int qsound_pending_samples;

static void qsound_flush_pending(void);

static void qsound_ring_push(int16_t l, int16_t r) {
	if (qsound_ring_count >= CPS1_AUDIO_RING_SIZE) {
		return;
	}
	qsound_ring_l[qsound_ring_tail] = l;
	qsound_ring_r[qsound_ring_tail] = r;
	qsound_ring_tail = (qsound_ring_tail + 1) & CPS1_AUDIO_RING_MASK;
	qsound_ring_count++;
}

static int qsound_ring_pop(int16_t* l, int16_t* r) {
	int head = qsound_ring_head;

	if (qsound_ring_count == 0) {
		return 0;
	}
	*l = qsound_ring_l[head];
	*r = qsound_ring_r[head];
	qsound_ring_head = (head + 1) & CPS1_AUDIO_RING_MASK;
	qsound_ring_count--;
	return 1;
}

static void qsound_control_tick(void) {
	switch (qsound_control.state) {
		case QS_STATE_REFRESH1:
			qsound_control.state = QS_STATE_NORMAL1;
			qsound_control.next_state = QS_STATE_NORMAL1;
			break;
		case QS_STATE_REFRESH2:
			qsound_control.state = QS_STATE_NORMAL2;
			qsound_control.next_state = QS_STATE_NORMAL2;
			break;
		case QS_STATE_NORMAL1:
		case QS_STATE_NORMAL2:
			if (!qsound_control.ready_flag) {
				qsound_control.ready_flag = 0x80;
			}
			qsound_control.state_counter++;
			if (qsound_control.state_counter > 5) {
				qsound_control.state_counter = 0;
				qsound_control.state = qsound_control.next_state;
			}
			break;
		default: {
			int mode = (qsound_control.state == QS_STATE_INIT2) ? 1 : 0;

			if (qsound_control.state_counter >= 2) {
				qsound_control.state_counter = 0;
				qsound_control.state = qsound_control.next_state;
			} else if (qsound_control.state_counter == 1) {
				qsound_control.state_counter++;
			} else {
				qsound_control.next_state = mode ? QS_STATE_REFRESH2 : QS_STATE_REFRESH1;
				if (qsound_control.ready_flag) {
					qsound_control.ready_flag = 0;
				}
				qsound_control.state_counter = 1;
			}
			break;
		}
	}
	z80_page_unmapped[7] = (uint8_t)qsound_control.ready_flag;
}

static void qsound_control_write(uint8_t offset, uint8_t data) {
	switch (offset) {
		case 0:
			qsound_control.data_latch = (uint16_t)((qsound_control.data_latch & 0x00FFu) | ((uint16_t)data << 8));
			break;
		case 1:
			qsound_control.data_latch = (uint16_t)((qsound_control.data_latch & 0xFF00u) | data);
			break;
		case 2:
			if (data == 0xE3u) {
				qsound_control.next_state = qsound_control.data_latch;
			}
			if (qsound_control.ready_flag) {
				qsound_control.ready_flag = 0;
			}
			break;
		default:
			break;
	}
	if (qsound_event_count >= QSOUND_EVENT_MAX) {
		qsound_flush_pending();
	}
	qsound_events[qsound_event_count].sample_pos = (uint16_t)qsound_pending_samples;
	qsound_events[qsound_event_count].offset = offset;
	qsound_events[qsound_event_count].data = data;
	qsound_event_count++;
	z80_page_unmapped[7] = (uint8_t)qsound_control.ready_flag;
}

static void qsound_flush_pending(void) {
	int event = 0;

	for (int sample = 0; sample < qsound_pending_samples; sample++) {
		while ((event < qsound_event_count) && (qsound_events[event].sample_pos <= sample)) {
			qsound_write(&qsound, qsound_events[event].offset, qsound_events[event].data);
			event++;
		}
		qsound_update_sample(&qsound);
		qsound_ring_push(qsound.out[0], qsound.out[1]);
	}
	while (event < qsound_event_count) {
		qsound_write(&qsound, qsound_events[event].offset, qsound_events[event].data);
		event++;
	}
	qsound_pending_samples = 0;
	qsound_event_count = 0;
	qsound_control.state = qsound.state;
	qsound_control.next_state = qsound.next_state;
	qsound_control.data_latch = qsound.data_latch;
	qsound_control.state_counter = qsound.state_counter;
	qsound_control.ready_flag = qsound.ready_flag;
	z80_page_unmapped[7] = qsound_read(&qsound);
}

typedef struct
{
	/* B, C, D, E, H, L, (HL), A. Keeping the byte registers contiguous lets
	   the decoder index them directly instead of branching per register. */
	uint8_t regs[8];
	uint8_t f;
	uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
	uint16_t ix, iy, sp, pc;
	uint8_t i, r, iff1, iff2, im;
	uint8_t irq_pending, after_ei;
	int halted;
	const uint8_t* sound_rom;
	const uint8_t* sound_opcodes;
	uint8_t* read_page[16];
	uint8_t* write_page[16];
	uint8_t parity[256];
	uint8_t szx[256];
} Z80;

static Z80 z80;
static int z80_tables_ready;

#define ZF_S 0x80
#define ZF_Z 0x40
#define ZF_Y 0x20
#define ZF_H 0x10
#define ZF_X 0x08
#define ZF_P 0x04
#define ZF_N 0x02
#define ZF_C 0x01

static int z80_cycle_carry;
static int z80_after_ei_grace;

/* Z80 memory map:
 *   0000-7FFF  QSound Z80 program ROM (Kabuki-decrypted opcode fetch)
 *   8000-BFFF  banked music data (6 x 16KB banks starting at ROM 0x10000)
 *   C000-CFFF  QSound shared RAM page 0
 *   D000-D002  QSound command registers
 *   D003       QSound music bank select
 *   D007       QSound ready status
 *   F000-FFFF  QSound shared RAM page 1
 */
static void z80_map_bank(int bank) {
	const uint8_t* base = g_cps1.sound_rom + 0x10000u + ((uint32_t)bank * 0x4000u);

	for (int i = 0; i < 4; i++) {
		z80.read_page[8 + i] = (uint8_t*)(base + (i * 0x1000));
	}
}

static void z80_init_mem_map(void) {
	const uint8_t* rom = g_cps1.sound_rom;

	if (rom == NULL) {
		return;
	}
	memset(z80_page_unmapped, 0xFF, sizeof(z80_page_unmapped));
	memset(z80_page_ff, 0xFF, sizeof(z80_page_ff));
	memset(z80_page_sink, 0x00, sizeof(z80_page_sink));
	for (int i = 0; i < 8; i++) {
		z80.read_page[i] = (uint8_t*)(rom + (i * 0x1000));
		z80.write_page[i] = z80_page_sink;
	}
	for (int i = 8; i < 12; i++) {
		z80.write_page[i] = z80_page_sink;
	}
	z80.write_page[12] = g_cps1.qsound_shared[0];
	z80.read_page[12] = g_cps1.qsound_shared[0];
	z80.write_page[13] = z80_page_sink;
	z80.read_page[13] = z80_page_unmapped;
	z80.write_page[14] = z80_page_sink;
	z80.read_page[14] = z80_page_ff;
	z80.write_page[15] = g_cps1.qsound_shared[1];
	z80.read_page[15] = g_cps1.qsound_shared[1];
	z80_map_bank(qsound_z80_bank);
}

static CPS_NOINLINE uint8_t z80_rd_slow(uint16_t addr) {
	if (addr < 0x8000u) {
		if (g_cps1.sound_rom != NULL) {
			return g_cps1.sound_rom[addr];
		}
		return 0xFFu;
	}
	if (addr < 0xC000u) {
		uint32_t offset = 0x10000u + ((uint32_t)qsound_z80_bank * 0x4000u) + (uint32_t)(addr - 0x8000u);

		if ((g_cps1.sound_rom != NULL) && (offset < CPS1_SOUND_ROM_SIZE)) {
			return g_cps1.sound_rom[offset];
		}
		return 0x00u;
	}
	if (addr < 0xD000u) {
		return g_cps1.qsound_shared[0][addr & 0x0FFFu];
	}
	if (addr == 0xD007u) {
		return qsound_read(&qsound);
	}
	if (addr >= 0xF000u) {
		return g_cps1.qsound_shared[1][addr & 0x0FFFu];
	}
	return 0xFFu;
}

static CPS_ALWAYS_INLINE uint8_t z80_rd_fast(uint16_t addr) {
	return z80.read_page[addr >> 12][addr & 0x0FFFu];
}

static CPS_ALWAYS_INLINE uint8_t z80_rd(uint16_t addr) {
	return z80_rd_fast(addr);
}

static CPS_NOINLINE void z80_wr_slow(uint16_t addr, uint8_t val) {
	if (addr >= 0xF000u) {
		g_cps1.qsound_shared[1][addr & 0x0FFFu] = val;
		return;
	}
	if ((addr >= 0xC000u) && (addr < 0xD000u)) {
		g_cps1.qsound_shared[0][addr & 0x0FFFu] = val;
		return;
	}
	if ((addr >= 0xD000u) && (addr <= 0xD002u)) {
		qsound_control_write((uint8_t)(addr & 3u), val);
		return;
	}
	if (addr == 0xD003u) {
		int bank = val & 0x0F;

		if ((0x10000u + (bank * 0x4000u)) >= CPS1_SOUND_ROM_SIZE) {
			bank = 0;
		}
		qsound_z80_bank = bank;
		z80_map_bank(bank);
		return;
	}
}

static CPS_ALWAYS_INLINE void z80_wr_fast(uint16_t addr, uint8_t val) {
	if ((addr & 0xF000u) == 0xD000u) {
		z80_wr_slow(addr, val);
		return;
	}
	z80.write_page[addr >> 12][addr & 0x0FFFu] = val;
}

static CPS_ALWAYS_INLINE void z80_wr(uint16_t addr, uint8_t val) {
	z80_wr_fast(addr, val);
}

static CPS_ALWAYS_INLINE uint8_t z80_fetch8_fast(void) {
	uint16_t pc = z80.pc;

	z80.pc = (uint16_t)(pc + 1u);
	if (pc < 0x8000u) {
		return z80.sound_rom[pc];
	}
	return z80_rd_slow(pc);
}

static CPS_ALWAYS_INLINE uint8_t z80_fetch8(void) {
	return z80_fetch8_fast();
}

static CPS_ALWAYS_INLINE uint16_t z80_fetch16(void);

static CPS_ALWAYS_INLINE uint16_t z80_fetch16_fast(void) {
	uint16_t pc = z80.pc;

	if (pc < 0x7FFEu) {
		const uint8_t* rom = z80.sound_rom;

		z80.pc = (uint16_t)(pc + 2u);
		return (uint16_t)(rom[pc] | ((uint16_t)rom[pc + 1u] << 8));
	}
	return z80_fetch16();
}

static CPS_ALWAYS_INLINE uint8_t z80_opcode_fetch8(void) {
	uint16_t pc = z80.pc;

	z80.pc = (uint16_t)(pc + 1u);
	if (pc < 0x8000u) {
		return z80.sound_opcodes[pc];
	}
	return z80_rd_slow(pc);
}

static CPS_ALWAYS_INLINE uint16_t z80_bc(void) {
	return (uint16_t)((z80.regs[0] << 8) | z80.regs[1]);
}
static CPS_ALWAYS_INLINE uint16_t z80_de(void) {
	return (uint16_t)((z80.regs[2] << 8) | z80.regs[3]);
}
static CPS_ALWAYS_INLINE uint16_t z80_hl(void) {
	return (uint16_t)((z80.regs[4] << 8) | z80.regs[5]);
}
static CPS_ALWAYS_INLINE void z80_set_bc(uint16_t v) {
	z80.regs[0] = (uint8_t)(v >> 8);
	z80.regs[1] = (uint8_t)v;
}
static CPS_ALWAYS_INLINE void z80_set_de(uint16_t v) {
	z80.regs[2] = (uint8_t)(v >> 8);
	z80.regs[3] = (uint8_t)v;
}
static CPS_ALWAYS_INLINE void z80_set_hl(uint16_t v) {
	z80.regs[4] = (uint8_t)(v >> 8);
	z80.regs[5] = (uint8_t)v;
}

static CPS_ALWAYS_INLINE uint16_t z80_get_hl16(int prefix) {
	if (prefix == 0xDD) {
		return z80.ix;
	}
	if (prefix == 0xFD) {
		return z80.iy;
	}
	return z80_hl();
}

static CPS_ALWAYS_INLINE void z80_set_hl16(int prefix, uint16_t v) {
	if (prefix == 0xDD) {
		z80.ix = v;
	} else if (prefix == 0xFD) {
		z80.iy = v;
	} else {
		z80_set_hl(v);
	}
}

static CPS_ALWAYS_INLINE uint16_t z80_get_rp(int prefix, int p) {
	switch (p) {
		case 0:
			return z80_bc();
		case 1:
			return z80_de();
		case 2:
			return z80_get_hl16(prefix);
		default:
			return z80.sp;
	}
}

static CPS_ALWAYS_INLINE void z80_set_rp(int prefix, int p, uint16_t v) {
	switch (p) {
		case 0:
			z80_set_bc(v);
			break;
		case 1:
			z80_set_de(v);
			break;
		case 2:
			z80_set_hl16(prefix, v);
			break;
		default:
			z80.sp = v;
			break;
	}
}

static CPS_ALWAYS_INLINE uint8_t* z80_reg8_ptr(int r) {
	return &z80.regs[r & 7];
}

/* DD/FD prefix substitutes IXH/IXL or IYH/IYL for register operands H/L
 * (except in indexed memory forms, where H/L stay the regular registers). */
static CPS_ALWAYS_INLINE uint8_t z80_get_reg8(int prefix, int r) {
	if (prefix != 0) {
		if (r == 4) {
			return (uint8_t)((prefix == 0xDD ? z80.ix : z80.iy) >> 8);
		}
		if (r == 5) {
			return (uint8_t)(prefix == 0xDD ? z80.ix : z80.iy);
		}
	}
	return z80.regs[r];
}

static CPS_ALWAYS_INLINE void z80_set_reg8(int prefix, int r, uint8_t v) {
	if (prefix != 0) {
		if (r == 4) {
			if (prefix == 0xDD) {
				z80.ix = (uint16_t)((z80.ix & 0x00FFu) | ((uint16_t)v << 8));
			} else {
				z80.iy = (uint16_t)((z80.iy & 0x00FFu) | ((uint16_t)v << 8));
			}
			return;
		}
		if (r == 5) {
			if (prefix == 0xDD) {
				z80.ix = (uint16_t)((z80.ix & 0xFF00u) | v);
			} else {
				z80.iy = (uint16_t)((z80.iy & 0xFF00u) | v);
			}
			return;
		}
	}
	z80.regs[r] = v;
}

static CPS_ALWAYS_INLINE uint16_t z80_fetch16(void) {
	uint8_t lo = z80_fetch8();
	uint8_t hi = z80_fetch8();
	return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static CPS_ALWAYS_INLINE void z80_push16(uint16_t v) {
	uint16_t sp = (uint16_t)(z80.sp - 2u);

	z80.sp = sp;
	z80_wr(sp, (uint8_t)v);
	z80_wr((uint16_t)(sp + 1u), (uint8_t)(v >> 8));
}

static CPS_ALWAYS_INLINE uint16_t z80_pop16(void) {
	uint16_t sp = z80.sp;
	uint16_t v = (uint16_t)(z80_rd(sp) | ((uint16_t)z80_rd((uint16_t)(sp + 1u)) << 8));

	z80.sp = (uint16_t)(sp + 2u);
	return v;
}

static CPS_ALWAYS_INLINE int z80_cond(int cc) {
	switch (cc & 7) {
		case 0:
			return !(z80.f & ZF_Z);
		case 1:
			return (z80.f & ZF_Z) != 0;
		case 2:
			return !(z80.f & ZF_C);
		case 3:
			return (z80.f & ZF_C) != 0;
		case 4:
			return !(z80.f & ZF_P);
		case 5:
			return (z80.f & ZF_P) != 0;
		case 6:
			return !(z80.f & ZF_S);
		default:
			return (z80.f & ZF_S) != 0;
	}
}

static uint8_t z80_add_a(uint8_t val, int carry) {
	unsigned a = z80.regs[7];
	unsigned t = a + (unsigned)val + (unsigned)carry;
	uint8_t r = (uint8_t)t;
	uint8_t f = z80.szx[r];

	if (((a & 0x0F) + ((unsigned)val & 0x0F) + (unsigned)carry) > 0x0F) {
		f |= ZF_H;
	}
	if (t > 0xFF) {
		f |= ZF_C;
	}
	if ((~(a ^ val) & (a ^ r)) & 0x80) {
		f |= ZF_P;
	}
	z80.f = f;
	return r;
}

static uint8_t z80_sub_a(uint8_t val, int carry, int store) {
	int a = z80.regs[7];
	int t = a - (int)val - carry;
	uint8_t r = (uint8_t)t;
	uint8_t f = (uint8_t)(z80.szx[r] | ZF_N);

	if (((a & 0x0F) - ((int)val & 0x0F) - carry) < 0) {
		f |= ZF_H;
	}
	if (t < 0) {
		f |= ZF_C;
	}
	if (((a ^ val) & (a ^ r)) & 0x80) {
		f |= ZF_P;
	}
	z80.f = f;
	return store ? r : (uint8_t)a;
}

static uint8_t z80_alu(int op, uint8_t val) {
	uint8_t r;

	switch (op) {
		case 0: /* ADD */
			return z80_add_a(val, 0);
		case 1: /* ADC */
			return z80_add_a(val, (z80.f & ZF_C) ? 1 : 0);
		case 2: /* SUB */
			return z80_sub_a(val, 0, 1);
		case 3: /* SBC */
			return z80_sub_a(val, (z80.f & ZF_C) ? 1 : 0, 1);
		case 4: /* AND */
			r = (uint8_t)(z80.regs[7] & val);
			z80.f = (uint8_t)(z80.szx[r] | ZF_H | (z80.parity[r] ? ZF_P : 0));
			return r;
		case 5: /* XOR */
			r = (uint8_t)(z80.regs[7] ^ val);
			z80.f = (uint8_t)(z80.szx[r] | (z80.parity[r] ? ZF_P : 0));
			return r;
		case 6: /* OR */
			r = (uint8_t)(z80.regs[7] | val);
			z80.f = (uint8_t)(z80.szx[r] | (z80.parity[r] ? ZF_P : 0));
			return r;
		default: /* CP */
			return z80_sub_a(val, 0, 0);
	}
}

static CPS_ALWAYS_INLINE uint8_t z80_inc8_val(uint8_t v) {
	uint8_t r = (uint8_t)(v + 1);
	z80.f = (uint8_t)((z80.f & ZF_C) | z80.szx[r] | (((v & 0x0F) == 0x0F) ? ZF_H : 0) | (v == 0x7F ? ZF_P : 0));
	return r;
}

static CPS_ALWAYS_INLINE uint8_t z80_dec8_val(uint8_t v) {
	uint8_t r = (uint8_t)(v - 1);
	z80.f = (uint8_t)((z80.f & ZF_C) | z80.szx[r] | (((v & 0x0F) == 0) ? ZF_H : 0) | ZF_N | (v == 0x80 ? ZF_P : 0));
	return r;
}

static uint8_t z80_rot_cb(int cy, uint8_t v) {
	uint8_t c = 0, r;

	switch (cy) {
		case 0:
			c = (uint8_t)(v >> 7);
			r = (uint8_t)((v << 1) | c);
			break;
		case 1:
			c = (uint8_t)(v & 1);
			r = (uint8_t)((v >> 1) | (c << 7));
			break;
		case 2:
			c = (uint8_t)(v >> 7);
			r = (uint8_t)((v << 1) | ((z80.f & ZF_C) ? 1 : 0));
			break;
		case 3:
			c = (uint8_t)(v & 1);
			r = (uint8_t)((v >> 1) | ((z80.f & ZF_C) ? 0x80 : 0));
			break;
		case 4:
			c = (uint8_t)(v >> 7);
			r = (uint8_t)(v << 1);
			break;
		case 5:
			c = (uint8_t)(v & 1);
			r = (uint8_t)((v >> 1) | (v & 0x80));
			break;
		case 6:
			c = (uint8_t)(v >> 7);
			r = (uint8_t)((v << 1) | 1);
			break;
		default:
			c = (uint8_t)(v & 1);
			r = (uint8_t)(v >> 1);
			break;
	}
	z80.f = (uint8_t)(z80.szx[r] | (z80.parity[r] ? ZF_P : 0) | c);
	return r;
}

static void z80_add_hl16(int prefix, uint16_t b) {
	uint16_t a = z80_get_hl16(prefix);
	uint32_t t = (uint32_t)a + (uint32_t)b;
	uint16_t r = (uint16_t)t;

	z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | ((r >> 8) & (ZF_Y | ZF_X)) | (t > 0xFFFF ? ZF_C : 0) | (((a ^ b ^ r) & 0x1000) ? ZF_H : 0));
	z80_set_hl16(prefix, r);
}

static void z80_adc_hl(uint16_t b) {
	uint32_t a = z80_hl();
	uint32_t c = (z80.f & ZF_C) ? 1u : 0u;
	uint32_t t = a + b + c;
	uint16_t r = (uint16_t)t;
	uint8_t f = (uint8_t)(((r >> 8) & (ZF_S | ZF_Y | ZF_X)) | (r ? 0 : ZF_Z));

	if ((a ^ b ^ r) & 0x1000) {
		f |= ZF_H;
	}
	if (~(a ^ b) & (a ^ r) & 0x8000) {
		f |= ZF_P;
	}
	if (t > 0xFFFF) {
		f |= ZF_C;
	}
	z80.f = f;
	z80_set_hl(r);
}

static void z80_sbc_hl(uint16_t b) {
	int32_t a = z80_hl();
	int32_t c = (z80.f & ZF_C) ? 1 : 0;
	int32_t t = a - (int32_t)b - c;
	uint16_t r = (uint16_t)t;
	uint8_t f = (uint8_t)(((r >> 8) & (ZF_S | ZF_Y | ZF_X)) | (r ? 0 : ZF_Z) | ZF_N);

	if ((a ^ b ^ r) & 0x1000) {
		f |= ZF_H;
	}
	if ((a ^ b) & (a ^ r) & 0x8000) {
		f |= ZF_P;
	}
	if (t < 0) {
		f |= ZF_C;
	}
	z80.f = f;
	z80_set_hl(r);
}

static void z80_daa(void) {
	uint8_t a = z80.regs[7];
	uint8_t corr = 0;
	uint8_t c = (uint8_t)(z80.f & ZF_C);

	if ((z80.f & ZF_H) || ((a & 0x0F) > 9)) {
		corr |= 0x06;
	}
	if (c || (a > 0x99)) {
		corr |= 0x60;
		c = ZF_C;
	}
	if (z80.f & ZF_N) {
		a = (uint8_t)(a - corr);
	} else {
		a = (uint8_t)(a + corr);
	}
	z80.regs[7] = a;
	z80.f = (uint8_t)(z80.szx[a] | (z80.parity[a] ? ZF_P : 0) | (z80.f & ZF_N) | c);
}

static CPS_ALWAYS_INLINE uint16_t z80_ea_indexed(int prefix) {
	int8_t d = (int8_t)z80_fetch8_fast();
	return (uint16_t)(z80_get_hl16(prefix) + (int)d);
}

static CPS_ALWAYS_INLINE uint8_t z80_add_fast(uint8_t val) {
	unsigned a = z80.regs[7];
	unsigned t = a + (unsigned)val;
	uint8_t r = (uint8_t)t;
	uint8_t f = z80.szx[r];

	if (((a & 0x0F) + ((unsigned)val & 0x0F)) > 0x0F) {
		f |= ZF_H;
	}
	if (t > 0xFF) {
		f |= ZF_C;
	}
	if ((~(a ^ val) & (a ^ r)) & 0x80) {
		f |= ZF_P;
	}
	z80.f = f;
	return r;
}

static CPS_ALWAYS_INLINE uint8_t z80_and_fast(uint8_t val) {
	uint8_t r = (uint8_t)(z80.regs[7] & val);
	z80.f = (uint8_t)(z80.szx[r] | ZF_H | (z80.parity[r] ? ZF_P : 0));
	return r;
}

static CPS_ALWAYS_INLINE uint8_t z80_or_fast(uint8_t val) {
	uint8_t r = (uint8_t)(z80.regs[7] | val);
	z80.f = (uint8_t)(z80.szx[r] | (z80.parity[r] ? ZF_P : 0));
	return r;
}

static CPS_NOINLINE int z80_exec_generic(int prefix, uint8_t op) {
	int x = op >> 6;
	int y = (op >> 3) & 7;
	int z = op & 7;
	int p = y >> 1;
	int q = y & 1;

	if (x == 0) {
		switch (z) {
			case 0:
				if (y == 0) {
					return 4;
				}
				if (y == 1) {
					uint8_t t = z80.regs[7];
					z80.regs[7] = z80.a2;
					z80.a2 = t;
					t = z80.f;
					z80.f = z80.f2;
					z80.f2 = t;
					return 4;
				}
				if (y == 2) {
					int8_t d = (int8_t)z80_fetch8();
					if (--z80.regs[0]) {
						z80.pc = (uint16_t)(z80.pc + (int)d);
						return 13;
					}
					return 8;
				}
				if (y == 3) {
					int8_t d = (int8_t)z80_fetch8();
					z80.pc = (uint16_t)(z80.pc + (int)d);
					return 12;
				}
				{
					int8_t d = (int8_t)z80_fetch8();
					if (z80_cond(y - 4)) {
						z80.pc = (uint16_t)(z80.pc + (int)d);
						return 12;
					}
					return 7;
				}
			case 1:
				if (q == 0) {
					uint16_t nn = z80_fetch16();
					if (p == 2) {
						z80_set_hl16(prefix, nn);
					} else {
						z80_set_rp(prefix, p, nn);
					}
					return 10;
				}
				z80_add_hl16(prefix, z80_get_rp(prefix, p));
				return 11;
			case 2:
				if (p == 0) {
					if (!q) {
						z80_wr(z80_bc(), z80.regs[7]);
					} else {
						z80.regs[7] = z80_rd(z80_bc());
					}
					return 7;
				}
				if (p == 1) {
					if (!q) {
						z80_wr(z80_de(), z80.regs[7]);
					} else {
						z80.regs[7] = z80_rd(z80_de());
					}
					return 7;
				}
				if (p == 2) {
					uint16_t nn = z80_fetch16();
					if (!q) {
						uint16_t v = z80_get_hl16(prefix);
						z80_wr(nn, (uint8_t)v);
						z80_wr((uint16_t)(nn + 1), (uint8_t)(v >> 8));
					} else {
						uint16_t v = (uint16_t)(z80_rd(nn) | ((uint16_t)z80_rd((uint16_t)(nn + 1)) << 8));
						z80_set_hl16(prefix, v);
					}
					return 16;
				}
				{
					uint16_t nn = z80_fetch16();
					if (!q) {
						z80_wr(nn, z80.regs[7]);
					} else {
						z80.regs[7] = z80_rd(nn);
					}
					return 13;
				}
			case 3:
				z80_set_rp(prefix, p, (uint16_t)(z80_get_rp(prefix, p) + (q ? -1 : 1)));
				return 6;
			case 4:
			case 5:
				if (y == 6) {
					uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
					uint8_t v = z80_rd(ea);
					v = (z == 4) ? z80_inc8_val(v) : z80_dec8_val(v);
					z80_wr(ea, v);
					return prefix ? 23 : 11;
				} else {
					uint8_t v = z80_get_reg8(prefix, y);
					v = (z == 4) ? z80_inc8_val(v) : z80_dec8_val(v);
					z80_set_reg8(prefix, y, v);
					return 4;
				}
			case 6:
				if (y == 6) {
					uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
					uint8_t n = z80_fetch8();
					z80_wr(ea, n);
					return prefix ? 19 : 10;
				}
				z80_set_reg8(prefix, y, z80_fetch8());
				return 7;
			default:
				switch (y) {
					case 0: {
						uint8_t c = (uint8_t)(z80.regs[7] >> 7);
						z80.regs[7] = (uint8_t)((z80.regs[7] << 1) | c);
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.regs[7] & (ZF_Y | ZF_X)) | c);
						break;
					}
					case 1: {
						uint8_t c = (uint8_t)(z80.regs[7] & 1);
						z80.regs[7] = (uint8_t)((z80.regs[7] >> 1) | (c << 7));
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.regs[7] & (ZF_Y | ZF_X)) | c);
						break;
					}
					case 2: {
						uint8_t c = (uint8_t)(z80.regs[7] >> 7);
						z80.regs[7] = (uint8_t)((z80.regs[7] << 1) | ((z80.f & ZF_C) ? 1 : 0));
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.regs[7] & (ZF_Y | ZF_X)) | c);
						break;
					}
					case 3: {
						uint8_t c = (uint8_t)(z80.regs[7] & 1);
						z80.regs[7] = (uint8_t)((z80.regs[7] >> 1) | ((z80.f & ZF_C) ? 0x80 : 0));
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.regs[7] & (ZF_Y | ZF_X)) | c);
						break;
					}
					case 4:
						z80_daa();
						break;
					case 5:
						z80.regs[7] = (uint8_t)~z80.regs[7];
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P | ZF_C)) | (z80.regs[7] & (ZF_Y | ZF_X)) | ZF_H | ZF_N);
						break;
					case 6:
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P | ZF_Y | ZF_X)) | ZF_C);
						break;
					default:
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P | ZF_Y | ZF_X)) ^ ZF_C);
						break;
				}
				return 4;
		}
	}

	if (x == 1) {
		if (op == 0x76) {
			z80.halted = 1;
			return 4;
		}
		if (y == 6) {
			uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
			z80_wr(ea, *z80_reg8_ptr(z));
			return prefix ? 19 : 7;
		}
		if (z == 6) {
			uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
			*z80_reg8_ptr(y) = z80_rd(ea);
			return prefix ? 19 : 7;
		}
		z80_set_reg8(prefix, y, z80_get_reg8(prefix, z));
		return 4;
	}

	if (x == 2) {
		if (z == 6) {
			uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
			z80.regs[7] = z80_alu(y, z80_rd(ea));
			return prefix ? 19 : 7;
		}
		z80.regs[7] = z80_alu(y, z80_get_reg8(prefix, z));
		return 4;
	}

	/* x == 3 */
	switch (z) {
		case 0:
			if (z80_cond(y)) {
				z80.pc = z80_pop16();
				return 11;
			}
			return 5;
		case 1:
			switch (y) {
				case 0:
					z80_set_bc(z80_pop16());
					return 10;
				case 1:
					z80.pc = z80_pop16();
					return 10;
				case 2:
					z80_set_de(z80_pop16());
					return 10;
				case 3: {
					uint8_t t;
					t = z80.regs[0];
					z80.regs[0] = z80.b2;
					z80.b2 = t;
					t = z80.regs[1];
					z80.regs[1] = z80.c2;
					z80.c2 = t;
					t = z80.regs[2];
					z80.regs[2] = z80.d2;
					z80.d2 = t;
					t = z80.regs[3];
					z80.regs[3] = z80.e2;
					z80.e2 = t;
					t = z80.regs[4];
					z80.regs[4] = z80.h2;
					z80.h2 = t;
					t = z80.regs[5];
					z80.regs[5] = z80.l2;
					z80.l2 = t;
					return 4;
				}
				case 4:
					z80_set_hl16(prefix, z80_pop16());
					return 10;
				case 5:
					z80.pc = z80_get_hl16(prefix);
					return 4;
				case 6: {
					uint16_t v = z80_pop16();
					z80.regs[7] = (uint8_t)(v >> 8);
					z80.f = (uint8_t)v;
					return 10;
				}
				default:
					z80.sp = z80_get_hl16(prefix);
					return 6;
			}
		case 2: {
			uint16_t nn = z80_fetch16();
			if (z80_cond(y)) {
				z80.pc = nn;
			}
			return 10;
		}
		case 3:
			if (y == 0) {
				z80.pc = z80_fetch16();
				return 10;
			}
			if (y == 2) {
				(void)z80_fetch8();
				return 11;
			}
			if (y == 3) {
				(void)z80_fetch8();
				z80.regs[7] = 0xFF;
				return 11;
			}
			if (y == 4) {
				uint8_t lo = z80_rd(z80.sp);
				uint8_t hi = z80_rd((uint16_t)(z80.sp + 1));
				uint16_t cur = z80_get_hl16(prefix);
				z80_wr(z80.sp, (uint8_t)cur);
				z80_wr((uint16_t)(z80.sp + 1), (uint8_t)(cur >> 8));
				z80_set_hl16(prefix, (uint16_t)(lo | ((uint16_t)hi << 8)));
				return 19;
			}
			if (y == 5) {
				uint8_t t = z80.regs[2];
				z80.regs[2] = z80.regs[4];
				z80.regs[4] = t;
				t = z80.regs[3];
				z80.regs[3] = z80.regs[5];
				z80.regs[5] = t;
				return 4;
			}
			if (y == 6) {
				z80.iff1 = z80.iff2 = 0;
				return 4;
			}
			z80.iff1 = z80.iff2 = 1;
			z80.after_ei = 1;
			return 4;
		case 4: {
			uint16_t nn = z80_fetch16();
			if (z80_cond(y)) {
				z80_push16(z80.pc);
				z80.pc = nn;
				return 17;
			}
			return 10;
		}
		case 5:
			if (y == 1) { /* CALL nn */
				uint16_t nn = z80_fetch16();
				z80_push16(z80.pc);
				z80.pc = nn;
				return 17;
			}
			{
				uint16_t v;
				if (p == 3) {
					v = (uint16_t)(((uint16_t)z80.regs[7] << 8) | z80.f);
				} else {
					v = z80_get_rp(prefix, p);
				}
				z80_push16(v);
				return 11;
			}
		case 6:
			z80.regs[7] = z80_alu(y, z80_fetch8());
			return 7;
		default:
			z80_push16(z80.pc);
			z80.pc = (uint16_t)(y * 8);
			return 11;
	}
}

static CPS_NOINLINE int z80_exec_ed(void) {
	uint8_t ed = z80_opcode_fetch8();
	int x = ed >> 6;
	int y = (ed >> 3) & 7;
	int z = ed & 7;

	if (x == 1) {
		switch (z) {
			case 0: /* IN r,(C) */
			case 1: /* OUT (C),r */
				return 12;
			case 2:
				if (y & 1) {
					z80_adc_hl(z80_get_rp(0, y >> 1));
				} else {
					z80_sbc_hl(z80_get_rp(0, y >> 1));
				}
				return 15;
			case 3: {
				uint16_t nn = z80_fetch16();
				int p = y >> 1;
				if ((y & 1) == 0) {
					uint16_t v = z80_get_rp(0, p);
					z80_wr(nn, (uint8_t)v);
					z80_wr((uint16_t)(nn + 1), (uint8_t)(v >> 8));
				} else {
					uint16_t v = (uint16_t)(z80_rd(nn) | ((uint16_t)z80_rd((uint16_t)(nn + 1)) << 8));
					z80_set_rp(0, p, v);
				}
				return 20;
			}
			case 4: {
				uint8_t v = z80.regs[7];
				z80.regs[7] = 0;
				z80.regs[7] = z80_sub_a(v, 0, 1);
				return 8;
			}
			case 5:
				z80.pc = z80_pop16();
				z80.iff1 = z80.iff2;
				return 14;
			case 6:
				if (y == 2 || y == 6) {
					z80.im = 1;
				} else if (y == 3 || y == 7) {
					z80.im = 2;
				} else {
					z80.im = 0;
				}
				return 8;
			default:
				switch (y) {
					case 0:
						z80.i = z80.regs[7];
						return 9;
					case 1:
						z80.r = z80.regs[7];
						return 9;
					case 2:
					case 3: {
						uint8_t v = (y == 2) ? z80.i : z80.r;
						z80.regs[7] = v;
						z80.f = (uint8_t)((z80.f & ZF_C) | z80.szx[v] | (z80.iff2 ? ZF_P : 0));
						return 9;
					}
					default:
						return 8;
				}
		}
	}

	if (x == 2 && y >= 4) {
		if (z == 0) {
			int dir = (y & 1) ? -1 : 1;
			int repeat = (y & 2) != 0;
			uint16_t hl = z80_hl();
			uint16_t de = z80_de();
			uint8_t v = z80_rd(hl);
			uint16_t bc;

			z80_wr(de, v);
			z80_set_hl((uint16_t)(hl + dir));
			z80_set_de((uint16_t)(de + dir));
			bc = (uint16_t)(z80_bc() - 1);
			z80_set_bc(bc);
			z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_C)) | (bc ? ZF_P : 0));
			if (repeat && bc) {
				z80.pc -= 2;
				return 21;
			}
			return 16;
		}
		if (z == 1) {
			int dir = (y & 1) ? -1 : 1;
			int repeat = (y & 2) != 0;
			uint8_t v = z80_rd(z80_hl());
			uint16_t bc;

			(void)z80_sub_a(v, 0, 0);
			z80_set_hl((uint16_t)(z80_hl() + dir));
			bc = (uint16_t)(z80_bc() - 1);
			z80_set_bc(bc);
			if (bc) {
				z80.f |= ZF_P;
			} else {
				z80.f &= (uint8_t)~ZF_P;
			}
			if (repeat && bc && !(z80.f & ZF_Z)) {
				z80.pc -= 2;
				return 21;
			}
			return 16;
		}
	}
	return 8;
}

/* CPS1 opcode fetches are Kabuki-decrypted, so the Mega Drive raw-memory
 * lookahead fusions are never available. Keep the useful DJNZ self-loop
 * acceleration and implement the remaining short operations directly. */
static CPS_Z80_SPLIT int z80_exec_10(int budget) {
	int8_t d = (int8_t)z80_fetch8_fast();

	if (d == -2) {
		int taken = (z80.regs[0] == 0) ? 255 : ((int)z80.regs[0] - 1);
		int orig_pc = (int)z80.pc - 2;

		if ((taken > 0) && (budget >= 13)) {
			int k = budget / 13;
			int cyc;

			if (k > taken) {
				k = taken;
			}
			z80.regs[0] = (uint8_t)((int)z80.regs[0] - k);
			cyc = k * 13;
			if ((k == taken) && ((budget - cyc) >= 8)) {
				z80.regs[0] = 0;
				z80.pc = (uint16_t)(orig_pc + 2);
				cyc += 8;
			} else {
				z80.pc = (uint16_t)orig_pc;
			}
			return cyc;
		}
		if (--z80.regs[0]) {
			z80.pc = (uint16_t)orig_pc;
			return 13;
		}
		return 8;
	}
	if (--z80.regs[0]) {
		z80.pc = (uint16_t)(z80.pc + (int)d);
		return 13;
	}
	return 8;
}

static CPS_Z80_SPLIT int z80_exec_cb(int prefix, int budget) {
	uint16_t ea = 0;

	(void)budget;
	uint8_t cb, v;
	int cy, cz, cx, is_mem;

	if (prefix) {
		ea = z80_ea_indexed(prefix);
		cb = z80_opcode_fetch8();
		is_mem = 1;
	} else {
		cb = z80_opcode_fetch8();
		is_mem = ((cb & 7) == 6);
		if (is_mem) {
			ea = z80_hl();
		}
	}
	cy = (cb >> 3) & 7;
	cz = cb & 7;
	cx = cb >> 6;
	v = is_mem ? z80_rd_fast(ea) : *z80_reg8_ptr(cz);

	if (cx == 1) {
		uint8_t f = (uint8_t)((z80.f & ZF_C) | ZF_H | (v & (ZF_Y | ZF_X)));
		if (cy == 7 && (v & 0x80)) {
			f |= ZF_S;
		}
		if (!(v & (1u << cy))) {
			f |= (uint8_t)(ZF_Z | ZF_P);
		}
		z80.f = f;
		return is_mem ? (prefix ? 20 : 12) : 8;
	}
	if ((!prefix) && (cx == 3) && (cy == 7) && (cz == 4)) {
		z80.regs[4] |= 0x80;
		return 8;
	}
	if (cx == 0) {
		v = z80_rot_cb(cy, v);
	} else if (cx == 2) {
		v = (uint8_t)(v & ~(1u << cy));
	} else {
		v = (uint8_t)(v | (1u << cy));
	}
	if (is_mem) {
		z80_wr_fast(ea, v);
		return prefix ? 23 : 15;
	}
	*z80_reg8_ptr(cz) = v;
	return 8;
}

static CPS_NOINLINE int z80_exec(uint8_t op, int budget) {
	int y = (op >> 3) & 7;

	if ((op & 0xC0) == 0x40) {
		int src = op & 7;
		int dst = (op >> 3) & 7;

		if (op == 0x76) {
			z80.halted = 1;
			return 4;
		}
		if (src == 6) {
			*z80_reg8_ptr(dst) = z80_rd_fast(z80_hl());
			return 7;
		}
		if (dst == 6) {
			z80_wr_fast(z80_hl(), *z80_reg8_ptr(src));
			return 7;
		}
		*z80_reg8_ptr(dst) = *z80_reg8_ptr(src);
		return 4;
	}
	if ((op & 0xC0) == 0x80) {
		int kind = (op >> 3) & 7;
		int src = op & 7;
		uint8_t val = (src == 6) ? z80_rd_fast(z80_hl()) : *z80_reg8_ptr(src);

		if (kind == 0) {
			z80.regs[7] = z80_add_fast(val);
		} else if (kind == 4) {
			z80.regs[7] = z80_and_fast(val);
		} else if (kind == 6) {
			z80.regs[7] = z80_or_fast(val);
		} else {
			z80.regs[7] = z80_alu(kind, val);
		}
		return (src == 6) ? 7 : 4;
	}

	(void)budget;
	{
		switch (op) {
			case 0x07: {
				uint8_t c = (uint8_t)(z80.regs[7] >> 7);

				z80.regs[7] = (uint8_t)((z80.regs[7] << 1) | c);
				z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.regs[7] & (ZF_Y | ZF_X)) | c);
				return 4;
			}
			case 0x08: {
				uint8_t t = z80.regs[7];

				z80.regs[7] = z80.a2;
				z80.a2 = t;
				t = z80.f;
				z80.f = z80.f2;
				z80.f2 = t;
				return 4;
			}
			case 0x0F: {
				uint8_t c = (uint8_t)(z80.regs[7] & 1);

				z80.regs[7] = (uint8_t)((z80.regs[7] >> 1) | (c << 7));
				z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.regs[7] & (ZF_Y | ZF_X)) | c);
				return 4;
			}
			case 0x10:
				return z80_exec_10(budget);
			case 0xE6:
				z80.regs[7] = z80_and_fast(z80_fetch8_fast());
				return 7;
			case 0xF3:
				z80.iff1 = 0;
				z80.iff2 = 0;
				return 4;
			case 0xFB:
				z80.iff1 = 1;
				z80.iff2 = 1;
				z80.after_ei = 1;
				return 4;
			case 0x36:
				z80_wr_fast(z80_hl(), z80_fetch8_fast());
				return 10;
			case 0xC6:
				z80.regs[7] = z80_add_fast(z80_fetch8_fast());
				return 7;
			case 0x22: {
				uint16_t nn = z80_fetch16_fast();
				uint16_t v = z80_hl();
				z80_wr_fast(nn, (uint8_t)v);
				z80_wr_fast((uint16_t)(nn + 1), (uint8_t)(v >> 8));
				return 16;
			}
			case 0x2A: {
				uint16_t nn = z80_fetch16_fast();
				uint8_t lo = z80_rd_fast(nn);
				uint8_t hi = z80_rd_fast((uint16_t)(nn + 1u));

				z80_set_hl((uint16_t)(lo | ((uint16_t)hi << 8)));
				return 16;
			}
			case 0x32: {
				uint16_t nn = z80_fetch16_fast();
				z80_wr_fast(nn, z80.regs[7]);
				return 13;
			}
			case 0x3A: {
				uint16_t nn = z80_fetch16_fast();

				z80.regs[7] = z80_rd_fast(nn);
				if ((nn == 0xD007u) && (z80.regs[7] == 0) && (z80.pc == 0x0A17u) && z80_ready_wait_ready && ((qsound_control.state == QS_STATE_NORMAL1) || (qsound_control.state == QS_STATE_NORMAL2)) && !z80.irq_pending && !z80_after_ei_grace) {
					int d = (CPS1_QSOUND_SAMPLE_UNITS - qsound_sample_accum + (CPS1_QSOUND_CYCLES_UNITS - 1)) / CPS1_QSOUND_CYCLES_UNITS;
					int loops = (d + 28) / 29;
					int total = (loops * 29) + 24;

					if ((qsound_irq_accum + total) < CPS1_Z80_IRQ_PERIOD) {
						z80.regs[7] = 1;
						z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | ZF_C);
						z80.pc = 0x0A1Au;
						return total;
					}
				}
				return 13;
			}
			case 0xD9: {
				uint8_t t;

				t = z80.regs[0];
				z80.regs[0] = z80.b2;
				z80.b2 = t;
				t = z80.regs[1];
				z80.regs[1] = z80.c2;
				z80.c2 = t;
				t = z80.regs[2];
				z80.regs[2] = z80.d2;
				z80.d2 = t;
				t = z80.regs[3];
				z80.regs[3] = z80.e2;
				z80.e2 = t;
				t = z80.regs[4];
				z80.regs[4] = z80.h2;
				z80.h2 = t;
				t = z80.regs[5];
				z80.regs[5] = z80.l2;
				z80.l2 = t;
				return 4;
			}
			case 0xAF:
				z80.regs[7] = 0;
				z80.f = (uint8_t)(ZF_Z | ZF_P);
				return 4;
			case 0xFE: {
				uint8_t imm = z80_fetch8_fast();

				(void)z80_sub_a(imm, 0, 0);
				return 7;
			}
			case 0xC3:
				z80.pc = z80_fetch16_fast();
				return 10;
			case 0xCA: {
				uint16_t nn = z80_fetch16_fast();
				if (z80.f & ZF_Z) {
					z80.pc = nn;
				}
				return 10;
			}
		}
	}

	if ((op & 0xE7u) == 0x20u) { /* JR cc */
		int8_t d = (int8_t)z80_fetch8_fast();

		if (z80_cond((op >> 3) & 3)) {
			z80.pc = (uint16_t)(z80.pc + (int)d);
			return 12;
		}
		return 7;
	}
	if (op == 0x18u) { /* JR */
		int8_t d = (int8_t)z80_fetch8_fast();

		z80.pc = (uint16_t)(z80.pc + (int)d);
		return 12;
	}
	if ((op & 0xC7) == 0x06 && y != 6) {
		z80_set_reg8(0, y, z80_fetch8_fast());
		return 7;
	}

	{
		/* Compact fast paths for the common control-flow, stack, immediate-ALU
		 * and register-pair opcodes that otherwise fall into the generic
		 * dispatcher. */
		if ((op & 0xC7u) == 0xC4u) { /* CALL cc,nn */
			uint16_t nn = z80_fetch16_fast();

			if (z80_cond((op >> 3) & 7)) {
				z80_push16(z80.pc);
				z80.pc = nn;
				return 17;
			}
			return 10;
		}
		if ((op & 0xC7u) == 0xC0u) { /* RET cc */
			if (z80_cond((op >> 3) & 7)) {
				z80.pc = z80_pop16();
				return 11;
			}
			return 5;
		}
		if (op == 0xC9u) { /* RET */
			z80.pc = z80_pop16();
			return 10;
		}
		if ((op & 0xC7u) == 0xC7u) { /* RST */
			z80_push16(z80.pc);
			z80.pc = (uint16_t)(((op >> 3) & 7) << 3);
			return 11;
		}
		if ((op & 0xCFu) == 0xC5u) { /* PUSH rr */
			int p = (op >> 4) & 3;

			{
				uint16_t v = (p == 3) ? (uint16_t)(((uint16_t)z80.regs[7] << 8) | z80.f) : z80_get_rp(0, p);

				z80_push16(v);
			}
			return 11;
		}
		if ((op & 0xCFu) == 0xC1u) { /* POP rr */
			int p = (op >> 4) & 3;
			uint16_t v = z80_pop16();

			if (p == 3) {
				z80.regs[7] = (uint8_t)(v >> 8);
				z80.f = (uint8_t)v;
			} else {
				z80_set_rp(0, p, v);
			}
			return 10;
		}
		if ((op & 0xC7u) == 0xC6u) { /* ALU A,n */
			z80.regs[7] = z80_alu((op >> 3) & 7, z80_fetch8_fast());
			return 7;
		}
		if ((op & 0xC7u) == 0xC2u) { /* JP cc,nn */
			uint16_t nn = z80_fetch16_fast();

			if (z80_cond((op >> 3) & 7)) {
				z80.pc = nn;
			}
			return 10;
		}
		if ((op & 0xCFu) == 0x01u) { /* LD rr,nn */
			z80_set_rp(0, (op >> 4) & 3, z80_fetch16_fast());
			return 10;
		}
		if (((op & 0xC7u) == 0x04u) || ((op & 0xC7u) == 0x05u)) { /* INC/DEC r */
			int r = (op >> 3) & 7;

			if (r != 6) {
				if ((op == 0x3Du) && (z80.pc == 0x13C0u) && z80_shl_loop_ready && !z80.irq_pending && !z80_after_ei_grace) {
					uint8_t a = z80.regs[7];
					int shifts = (a <= 128u) ? (int)a : 0;
					int cyc = (shifts * 35) + 14;

					if ((qsound_irq_accum + cyc) < CPS1_Z80_IRQ_PERIOD) {
						uint16_t hl = z80_hl();

						if (shifts >= 16) {
							hl = 0;
						} else if (shifts > 0) {
							hl = (uint16_t)(hl << shifts);
						}
						z80.regs[7] = z80_dec8_val((a <= 128u) ? 0u : a);
						z80_set_hl(hl);
						z80.pc = 0x13C7u;
						return cyc;
					}
				}
				{
					uint8_t v = z80_get_reg8(0, r);

					v = ((op & 7u) == 4u) ? z80_inc8_val(v) : z80_dec8_val(v);
					z80_set_reg8(0, r, v);
				}
				return 4;
			}
		}
		if ((op & 0xCFu) == 0x09u) { /* ADD HL,rr */
			z80_add_hl16(0, z80_get_rp(0, (op >> 4) & 3));
			return 11;
		}
		if ((op & 0xCFu) == 0x03u) { /* INC rr */
			int p = (op >> 4) & 3;

			z80_set_rp(0, p, (uint16_t)(z80_get_rp(0, p) + 1));
			return 6;
		}
		if ((op & 0xCFu) == 0x0Bu) { /* DEC rr */
			int p = (op >> 4) & 3;

			z80_set_rp(0, p, (uint16_t)(z80_get_rp(0, p) - 1));
			return 6;
		}
		if (op == 0x0Au) { /* LD A,(BC) */
			z80.regs[7] = z80_rd_fast(z80_bc());
			return 7;
		}
		if ((op == 0x34u) || (op == 0x35u)) { /* INC/DEC (HL) */
			uint16_t hl = z80_hl();
			uint8_t v = z80_rd_fast(hl);

			v = (op == 0x34u) ? z80_inc8_val(v) : z80_dec8_val(v);
			z80_wr_fast(hl, v);
			return 11;
		}
		if (op == 0xE9u) { /* JP (HL) */
			z80.pc = z80_hl();
			return 4;
		}
		if (op == 0xEBu) { /* EX DE,HL */
			uint8_t t = z80.regs[2];

			z80.regs[2] = z80.regs[4];
			z80.regs[4] = t;
			t = z80.regs[3];
			z80.regs[3] = z80.regs[5];
			z80.regs[5] = t;
			return 4;
		}
		if (op == 0xF9u) { /* LD SP,HL */
			z80.sp = z80_hl();
			return 6;
		}
	}

	return z80_exec_generic(0, op);
}

static CPS_NOINLINE int z80_exec_dd(int prefix, uint8_t op, int budget) {
	int y = (op >> 3) & 7;

	if (op == 0xCBu) {
		return z80_exec_cb(prefix, budget);
	}
	if (((op & 0xC7u) == 0x46u) && (y != 6)) { /* LD r,(IX/IY+d) */
		uint16_t ea = z80_ea_indexed(prefix);
		uint8_t v = z80_rd_fast(ea);

		z80.regs[y] = v;
		return 19;
	}
	if (((op & 0xF8u) == 0x70u) && ((op & 7u) != 6)) { /* LD (IX/IY+d),r */
		uint16_t ea = z80_ea_indexed(prefix);

		z80_wr_fast(ea, z80.regs[op & 7u]);
		return 19;
	}
	if (op == 0x21u) { /* LD IX/IY,nn */
		z80_set_hl16(prefix, z80_fetch16_fast());
		return 10;
	}
	if (op == 0x36u) { /* LD (IX/IY+d),n */
		uint16_t ea = z80_ea_indexed(prefix);
		uint8_t n = z80_fetch8_fast();

		z80_wr_fast(ea, n);
		return 19;
	}
	if (((op & 0xC0u) == 0x80u) && ((op & 7u) == 6u)) { /* ALU A,(IX/IY+d) */
		uint16_t ea = z80_ea_indexed(prefix);
		uint8_t val = z80_rd_fast(ea);
		int kind = (op >> 3) & 7;

		if (kind == 0) {
			z80.regs[7] = z80_add_fast(val);
		} else if (kind == 4) {
			z80.regs[7] = z80_and_fast(val);
		} else if (kind == 6) {
			z80.regs[7] = z80_or_fast(val);
		} else {
			z80.regs[7] = z80_alu(kind, val);
		}
		return 19;
	}
	if ((op & 0xCFu) == 0x09u) { /* ADD IX/IY,rr */
		z80_add_hl16(prefix, z80_get_rp(prefix, (op >> 4) & 3u));
		return 11;
	}
	return z80_exec_generic(prefix, op);
}

static CPS_ALWAYS_INLINE int z80_step(int budget) {
	uint8_t op = z80_opcode_fetch8();
	int prefix = 0;

	(void)budget;
	while ((op == 0xDDu) || (op == 0xFDu)) {
		prefix = op;
		op = z80_opcode_fetch8();
	}
	if (op == 0xEDu) {
		return z80_exec_ed();
	}
	if (prefix) {
		return z80_exec_dd(prefix, op, budget);
	}
	if (op == 0xCBu) {
		return z80_exec_cb(0, budget);
	}
	if (op == 0xCDu) {
		uint16_t nn = z80_fetch16_fast();

		z80_push16(z80.pc);
		z80.pc = nn;
		return 17;
	}
	return z80_exec(op, budget);
}
static CPS_ALWAYS_INLINE int z80_take_interrupt(void) {
	z80.irq_pending = 0;
	z80.halted = 0;
	z80.iff1 = 0;
	z80.iff2 = 0;
	if (z80.im == 2) {
		uint16_t vec = (uint16_t)(((uint16_t)z80.i << 8) | 0xFFu);
		uint16_t target = (uint16_t)(z80_rd(vec) | ((uint16_t)z80_rd((uint16_t)(vec + 1)) << 8));

		z80_push16(z80.pc);
		z80.pc = target;
		return 19;
	}
	z80_push16(z80.pc);
	z80.pc = 0x0038;
	return 13;
}

static void z80_init_tables(void) {
	if (z80_tables_ready) {
		return;
	}
	for (int i = 0; i < 256; i++) {
		uint8_t x = (uint8_t)i;
		uint8_t p;

		x ^= x >> 4;
		x ^= x >> 2;
		x ^= x >> 1;
		p = (uint8_t)(x & 1u);
		z80.parity[i] = p;
		z80.szx[i] = (uint8_t)((i & (ZF_S | ZF_Y | ZF_X)) | (i ? 0 : ZF_Z));
	}
	z80_tables_ready = 1;
}

static void z80_reset_cpu(void) {
	memset(&z80, 0, offsetof(Z80, sound_rom));
	z80.regs[7] = 0xFFu;
	z80.f = 0xFFu;
	z80.sp = 0xFFFFu;
	z80.ix = 0xFFFFu;
	z80.iy = 0xFFFFu;
	z80_cycle_carry = 0;
	z80_after_ei_grace = 0;
}

/* Straight-line table mixing helper in dino's QSound Z80 driver
 * (0x29CB..0x2A7F). It is called ~23 times per video frame and accounts for
 * more than half of all interpreted Z80 instructions, so evaluate it natively.
 * The signature is checked before enabling this path. */
static CPS_NOINLINE uint8_t z80_fast_mul_table(void) {
	const uint8_t* rom = g_cps1.sound_rom;
	uint8_t h0 = z80.regs[4];
	uint8_t l0 = z80.regs[5];
	uint8_t d0 = z80.regs[2];
	uint8_t e0 = z80.regs[3];
	uint16_t t1, t2, t3, t4;
	uint16_t hi_t4, x, y;
	uint16_t bc_val, ret;
	uint8_t final_a;
	int carry;

	if (rom == NULL) {
		return 0;
	}
	t1 = (uint16_t)((uint16_t)(rom[0x2A81u + ((((uint16_t)(h0 & 0x0Fu) << 8) | d0) * 2u)] | ((uint16_t)rom[0x2A82u + ((((uint16_t)(h0 & 0x0Fu) << 8) | d0) * 2u)] << 8)) + (uint16_t)((uint16_t)rom[0x4A81u + ((((uint16_t)(h0 >> 4) << 8) | d0) * 2u)] | ((uint16_t)rom[0x4A82u + ((((uint16_t)(h0 >> 4) << 8) | d0) * 2u)] << 8)));
	t2 = (uint16_t)((uint16_t)(rom[0x2A81u + ((((uint16_t)(l0 & 0x0Fu) << 8) | d0) * 2u)] | ((uint16_t)rom[0x2A82u + ((((uint16_t)(l0 & 0x0Fu) << 8) | d0) * 2u)] << 8)) + (uint16_t)((uint16_t)rom[0x4A81u + ((((uint16_t)(l0 >> 4) << 8) | d0) * 2u)] | ((uint16_t)rom[0x4A82u + ((((uint16_t)(l0 >> 4) << 8) | d0) * 2u)] << 8)));
	t3 = (uint16_t)((uint16_t)(rom[0x2A81u + ((((uint16_t)(h0 & 0x0Fu) << 8) | e0) * 2u)] | ((uint16_t)rom[0x2A82u + ((((uint16_t)(h0 & 0x0Fu) << 8) | e0) * 2u)] << 8)) + (uint16_t)((uint16_t)rom[0x4A81u + ((((uint16_t)(h0 >> 4) << 8) | e0) * 2u)] | ((uint16_t)rom[0x4A82u + ((((uint16_t)(h0 >> 4) << 8) | e0) * 2u)] << 8)));
	final_a = rom[0x4A81u + ((((uint16_t)(l0 >> 4) << 8) | e0) * 2u)];
	t4 = (uint16_t)((uint16_t)(rom[0x2A81u + ((((uint16_t)(l0 & 0x0Fu) << 8) | e0) * 2u)] | ((uint16_t)rom[0x2A82u + ((((uint16_t)(l0 & 0x0Fu) << 8) | e0) * 2u)] << 8)) + (uint16_t)((uint16_t)final_a | ((uint16_t)rom[0x4A82u + ((((uint16_t)(l0 >> 4) << 8) | e0) * 2u)] << 8)));

	/* The original also stores the initial HL/DE at F000..F003. */
	g_cps1.qsound_shared[1][0] = (uint8_t)l0;
	g_cps1.qsound_shared[1][1] = h0;
	g_cps1.qsound_shared[1][2] = e0;
	g_cps1.qsound_shared[1][3] = d0;

	/* 2A6F..2A76: E = T4.lo, C/B hold (T3 + T4.hi) then add T2. */
	hi_t4 = (uint16_t)(t4 >> 8);
	x = (uint16_t)(t3 + hi_t4);
	y = (uint16_t)(x + t2);
	carry = ((uint32_t)x + (uint32_t)t2) > 0xFFFFu;
	e0 = (uint8_t)t4;
	d0 = (uint8_t)y;
	bc_val = (uint16_t)(((uint16_t)(carry ? 1u : 0u) << 8) | (uint16_t)(y >> 8));

	/* 2A7B RL B: B becomes 0 or 1; flags from that rotation are the input
	   to the final ADD HL,BC. */
	z80.f = (uint8_t)(z80.szx[(uint8_t)carry] | (z80.parity[(uint8_t)carry] ? ZF_P : 0));
	z80.regs[4] = (uint8_t)(t1 >> 8);
	z80.regs[5] = (uint8_t)t1;
	z80_add_hl16(0, bc_val);

	z80.regs[0] = (uint8_t)(carry ? 1u : 0u);
	z80.regs[1] = (uint8_t)(y >> 8);
	z80.regs[2] = d0;
	z80.regs[3] = e0;
	z80.regs[7] = final_a;

	/* The three PUSHes leave stale words below SP, which is visible in shared
	   RAM; preserve the final byte values as well. */
	{
		uint16_t sp = z80.sp;

		ret = (uint16_t)(z80_rd_fast(sp) | ((uint16_t)z80_rd_fast((uint16_t)(sp + 1u)) << 8));
		z80_wr_fast((uint16_t)(sp - 2u), (uint8_t)t1);
		z80_wr_fast((uint16_t)(sp - 1u), (uint8_t)(t1 >> 8));
		z80_wr_fast((uint16_t)(sp - 4u), (uint8_t)t2);
		z80_wr_fast((uint16_t)(sp - 3u), (uint8_t)(t2 >> 8));
		z80_wr_fast((uint16_t)(sp - 6u), (uint8_t)t3);
		z80_wr_fast((uint16_t)(sp - 5u), (uint8_t)(t3 >> 8));
	}
	z80.sp = (uint16_t)(z80.sp + 2u);
	z80.pc = ret;
	return 1;
}

static CPS_NOINLINE void qsound_advance_time_slow(int cycles) {
	qsound_irq_accum += cycles;
	while (qsound_irq_accum >= CPS1_Z80_IRQ_PERIOD) {
		qsound_irq_accum -= CPS1_Z80_IRQ_PERIOD;
		z80.irq_pending = 1;
	}
	qsound_sample_accum += cycles * CPS1_QSOUND_CYCLES_UNITS;
	while (qsound_sample_accum >= CPS1_QSOUND_SAMPLE_UNITS) {
		qsound_sample_accum -= CPS1_QSOUND_SAMPLE_UNITS;
		qsound_control_tick();
		qsound_pending_samples++;
	}
}

static CPS_ALWAYS_INLINE void qsound_advance_time(int cycles) {
	int irq_accum = qsound_irq_accum + cycles;
	int sample_accum = qsound_sample_accum + (cycles * CPS1_QSOUND_CYCLES_UNITS);

	if ((irq_accum >= CPS1_Z80_IRQ_PERIOD) || (sample_accum >= CPS1_QSOUND_SAMPLE_UNITS)) {
		qsound_advance_time_slow(cycles);
		return;
	}
	qsound_irq_accum = irq_accum;
	qsound_sample_accum = sample_accum;
}

static CPS_ALWAYS_INLINE void qsound_advance_time_local(int cycles, int* irq_acc, int* sample_acc) {
	int irq_accum = *irq_acc + cycles;
	int sample_accum = *sample_acc + (cycles * CPS1_QSOUND_CYCLES_UNITS);

	if ((irq_accum >= CPS1_Z80_IRQ_PERIOD) || (sample_accum >= CPS1_QSOUND_SAMPLE_UNITS)) {
		qsound_irq_accum = *irq_acc;
		qsound_sample_accum = *sample_acc;
		qsound_advance_time_slow(cycles);
		*irq_acc = qsound_irq_accum;
		*sample_acc = qsound_sample_accum;
		return;
	}
	*irq_acc = irq_accum;
	*sample_acc = sample_accum;
}

static void z80_run_cycles(int cycles) {
	int left = cycles + z80_cycle_carry;
	int irq_acc = qsound_irq_accum;
	int sample_acc = qsound_sample_accum;

	z80_cycle_carry = 0;
	while (left > 0) {
		if (!z80.irq_pending && !z80.after_ei && !z80.halted) {
			if ((z80.pc == 0x00BEu) && z80_wait_loop_ready && (g_cps1.qsound_shared[1][4] == g_cps1.qsound_shared[1][5])) {
				/* Wait for the 250 Hz QSound timer:
				   LD HL,0F005h; LD A,(0F004h); CP (HL); JP Z,00BEh = 40 cycles. */
				int iterations = (left + 39) / 40;
				int irq_iterations = (CPS1_Z80_IRQ_PERIOD - irq_acc - 1) / 40;

				if (iterations > irq_iterations) {
					iterations = irq_iterations;
				}
				if (iterations > 0) {
					int skipped = iterations * 40;

					qsound_advance_time_local(skipped, &irq_acc, &sample_acc);
					left -= skipped;
					z80.pc = 0x00BEu;
					z80.regs[4] = 0xF0u;
					z80.regs[5] = 0x05u;
					z80.regs[7] = g_cps1.qsound_shared[1][4];
					z80.f = (uint8_t)(ZF_Z | ZF_N);
					continue;
				}
			}
			if ((z80.pc == 0x00A1u) && z80_cmd_loop_ready && (g_cps1.qsound_shared[0][0x0FFF] != 0xFFu)) {
				/* Wait for the main CPU command handshake:
				   LD A,(0CFFFh); CP 0FFh; JP NZ,00A1h = 30 cycles. */
				int iterations = (left + 29) / 30;
				int irq_iterations = (CPS1_Z80_IRQ_PERIOD - irq_acc - 1) / 30;

				if (iterations > irq_iterations) {
					iterations = irq_iterations;
				}
				if (iterations > 0) {
					int skipped = iterations * 30;

					qsound_advance_time_local(skipped, &irq_acc, &sample_acc);
					left -= skipped;
					continue;
				}
			}
		}
		if ((z80.pc == 0x29CBu) && z80_mul_table_ready && !z80.after_ei && !z80.irq_pending && ((irq_acc + 986) < CPS1_Z80_IRQ_PERIOD)) {
			(void)z80_fast_mul_table();
			qsound_advance_time_local(986, &irq_acc, &sample_acc);
			left -= 986;
			continue;
		}
		if (z80.halted) {
			if (z80.irq_pending && z80.iff1) {
				z80.halted = 0;
			} else {
				int chunk = left;
				int dist_q = (CPS1_QSOUND_SAMPLE_UNITS - sample_acc + CPS1_QSOUND_CYCLES_UNITS - 1) / CPS1_QSOUND_CYCLES_UNITS;
				int dist_irq = CPS1_Z80_IRQ_PERIOD - irq_acc;

				if (dist_q < 1) {
					dist_q = 1;
				}
				if (dist_irq < 1) {
					dist_irq = 1;
				}
				if (chunk > dist_q) {
					chunk = dist_q;
				}
				if (chunk > dist_irq) {
					chunk = dist_irq;
				}
				qsound_advance_time_local(chunk, &irq_acc, &sample_acc);
				left -= chunk;
				continue;
			}
		}
		{
			int grace = 0;
			int cyc;

			if (z80.after_ei) {
				z80.after_ei = 0;
				grace = 1;
			} else if (z80.irq_pending && z80.iff1) {
				cyc = z80_take_interrupt();
				qsound_advance_time_local(cyc, &irq_acc, &sample_acc);
				left -= cyc;
				continue;
			}
			if (grace) {
				z80_after_ei_grace = 1;
			}
			if ((z80.pc == 0x0A14u) || (z80.pc == 0x13BFu)) {
				qsound_irq_accum = irq_acc;
				qsound_sample_accum = sample_acc;
				cyc = z80_step(left);
				irq_acc = qsound_irq_accum;
				sample_acc = qsound_sample_accum;
			} else {
				cyc = z80_step(left);
			}
			if (grace) {
				z80_after_ei_grace = 0;
			}
			qsound_advance_time_local(cyc, &irq_acc, &sample_acc);
			left -= cyc;
		}
	}
	qsound_irq_accum = irq_acc;
	qsound_sample_accum = sample_acc;
	if (!z80.halted) {
		z80_cycle_carry = left;
	}
}

/* Dino's Kabuki Z80 opcode decoder (MAME kabuki.cpp dino_decode keys). */
static int kabuki_bitswap1(int src, int key, int select) {
	if (select & (1 << ((key >> 0) & 7))) {
		src = (src & 0xfc) | ((src & 0x01) << 1) | ((src & 0x02) >> 1);
	}
	if (select & (1 << ((key >> 4) & 7))) {
		src = (src & 0xf3) | ((src & 0x04) << 1) | ((src & 0x08) >> 1);
	}
	if (select & (1 << ((key >> 8) & 7))) {
		src = (src & 0xcf) | ((src & 0x10) << 1) | ((src & 0x20) >> 1);
	}
	if (select & (1 << ((key >> 12) & 7))) {
		src = (src & 0x3f) | ((src & 0x40) << 1) | ((src & 0x80) >> 1);
	}
	return src;
}

static int kabuki_bitswap2(int src, int key, int select) {
	if (select & (1 << ((key >> 12) & 7))) {
		src = (src & 0xfc) | ((src & 0x01) << 1) | ((src & 0x02) >> 1);
	}
	if (select & (1 << ((key >> 8) & 7))) {
		src = (src & 0xf3) | ((src & 0x04) << 1) | ((src & 0x08) >> 1);
	}
	if (select & (1 << ((key >> 4) & 7))) {
		src = (src & 0xcf) | ((src & 0x10) << 1) | ((src & 0x20) >> 1);
	}
	if (select & (1 << ((key >> 0) & 7))) {
		src = (src & 0x3f) | ((src & 0x40) << 1) | ((src & 0x80) >> 1);
	}
	return src;
}

static int kabuki_bytedecode(int src, int swap_key1, int swap_key2, int xor_key, int select) {
	src = kabuki_bitswap1(src, swap_key1 & 0xffff, select & 0xff);
	src = ((src & 0x7f) << 1) | ((src & 0x80) >> 7);
	src = kabuki_bitswap2(src, swap_key1 >> 16, select & 0xff);
	src ^= xor_key;
	src = ((src & 0x7f) << 1) | ((src & 0x80) >> 7);
	src = kabuki_bitswap2(src, swap_key2 & 0xffff, select >> 8);
	src = ((src & 0x7f) << 1) | ((src & 0x80) >> 7);
	src = kabuki_bitswap1(src, swap_key2 >> 16, select >> 8);
	return src;
}

typedef struct
{
	uint32_t swap_key1;
	uint32_t swap_key2;
	int addr_key;
	int xor_key;
} CPS1KabukiKey;

/* Kabuki keys from MAME kabuki.cpp for the four CPS1 QSound drivers. */
static const CPS1KabukiKey cps1_kabuki_keys[] = {
	{ 0x76543210u, 0x24601357u, 0x4343, 0x43 }, /* dino */
	{ 0x01234567u, 0x54163072u, 0x5151, 0x51 }, /* wof */
	{ 0x67452103u, 0x75316024u, 0x2222, 0x22 }, /* punisher */
	{ 0x54321076u, 0x65432107u, 0x3131, 0x19 } /* slammast */
};

void cps1_qsound_decode_opcodes(void) {
	const CPS1KabukiKey* key;

	if ((g_cps1.sound_rom == NULL) || (g_cps1.sound_opcodes == NULL) || (g_cps1.config == NULL)) {
		return;
	}
	if (g_cps1.config->kabuki_id >= (sizeof(cps1_kabuki_keys) / sizeof(cps1_kabuki_keys[0]))) {
		return;
	}
	key = &cps1_kabuki_keys[g_cps1.config->kabuki_id];
	for (int addr = 0; addr < CPS1_Z80_OPCODE_SIZE; addr++) {
		uint8_t raw = g_cps1.sound_rom[addr];
		int opcode_select = addr + key->addr_key;
		int data_select = ((addr ^ 0x1FC0) + key->addr_key) + 1;

		if (g_cps1.sound_raw != NULL) {
			g_cps1.sound_raw[addr] = raw;
		}
		g_cps1.sound_opcodes[addr] = (uint8_t)kabuki_bytedecode(raw, key->swap_key1, key->swap_key2, key->xor_key, opcode_select);
		g_cps1.sound_rom[addr] = (uint8_t)kabuki_bytedecode(raw, key->swap_key1, key->swap_key2, key->xor_key, data_select);
	}
}

void cps1_qsound_reset(void) {
	qsound_init(&qsound, g_cps1.sample_rom, g_cps1.sample_rom_size);
	qsound_ring_head = 0;
	qsound_ring_tail = 0;
	qsound_ring_count = 0;
	qsound_prev_l = 0;
	qsound_prev_r = 0;
	qsound_next_l = 0;
	qsound_next_r = 0;
	qsound_have_resampler = 0;
	qsound_resample_frac = 0;
	qsound_sample_accum = 0;
	qsound_irq_accum = 0;
	qsound_z80_bank = 0;
	memset(&qsound_control, 0, sizeof(qsound_control));
	qsound_control.state = QS_STATE_BOOT;
	qsound_event_count = 0;
	qsound_pending_samples = 0;
	z80.sound_rom = g_cps1.sound_rom;
	z80.sound_opcodes = g_cps1.sound_opcodes;
	z80_init_tables();
	z80_init_mem_map();
	z80_page_unmapped[7] = qsound_read(&qsound);
	z80_reset_cpu();
	z80_wait_loop_ready = ((g_cps1.sound_rom != NULL) && (g_cps1.sound_opcodes != NULL) && (g_cps1.sound_opcodes[0x00BE] == 0x21u) && (g_cps1.sound_rom[0x00BF] == 0x05u) && (g_cps1.sound_rom[0x00C0] == 0xF0u) && (g_cps1.sound_opcodes[0x00C1] == 0x3Au) && (g_cps1.sound_rom[0x00C2] == 0x04u) && (g_cps1.sound_rom[0x00C3] == 0xF0u) && (g_cps1.sound_opcodes[0x00C4] == 0xBEu) && (g_cps1.sound_opcodes[0x00C5] == 0xCAu) && (g_cps1.sound_rom[0x00C6] == 0xBEu) && (g_cps1.sound_rom[0x00C7] == 0x00u));
	z80_cmd_loop_ready = ((g_cps1.sound_rom != NULL) && (g_cps1.sound_opcodes != NULL) && (g_cps1.sound_opcodes[0x00A1] == 0x3Au) && (g_cps1.sound_rom[0x00A2] == 0xFFu) && (g_cps1.sound_rom[0x00A3] == 0xCFu) && (g_cps1.sound_opcodes[0x00A4] == 0xFEu) && (g_cps1.sound_rom[0x00A5] == 0xFFu) && (g_cps1.sound_opcodes[0x00A6] == 0xC2u) && (g_cps1.sound_rom[0x00A7] == 0xA1u) && (g_cps1.sound_rom[0x00A8] == 0x00u));
	z80_mul_table_ready = ((g_cps1.sound_rom != NULL) && (g_cps1.sound_opcodes != NULL) && (g_cps1.sound_opcodes[0x29CB] == 0x22u) && (g_cps1.sound_rom[0x29CC] == 0x00u) && (g_cps1.sound_rom[0x29CD] == 0xF0u) && (g_cps1.sound_opcodes[0x29CE] == 0xEDu) && (g_cps1.sound_opcodes[0x29CF] == 0x53u) && (g_cps1.sound_rom[0x29D0] == 0x02u) && (g_cps1.sound_rom[0x29D1] == 0xF0u) && (g_cps1.sound_rom[0x29D9] == 0x81u) && (g_cps1.sound_rom[0x29DA] == 0x2Au) && (g_cps1.sound_opcodes[0x2A7B] == 0xCBu) && (g_cps1.sound_opcodes[0x2A7C] == 0x10u) && (g_cps1.sound_opcodes[0x2A7E] == 0x09u) && (g_cps1.sound_opcodes[0x2A7F] == 0xC9u));
	z80_ready_wait_ready = ((g_cps1.sound_opcodes != NULL) && (g_cps1.sound_rom != NULL) && (g_cps1.sound_opcodes[0x0A14] == 0x3Au) && (g_cps1.sound_rom[0x0A15] == 0x07u) && (g_cps1.sound_rom[0x0A16] == 0xD0u) && (g_cps1.sound_opcodes[0x0A17] == 0x07u) && (g_cps1.sound_opcodes[0x0A18] == 0x30u) && (g_cps1.sound_rom[0x0A19] == 0xFAu));
	z80_shl_loop_ready = ((g_cps1.sound_opcodes != NULL) && (g_cps1.sound_rom != NULL) && (g_cps1.sound_opcodes[0x13BF] == 0x3Du) && (g_cps1.sound_opcodes[0x13C0] == 0xFAu) && (g_cps1.sound_rom[0x13C1] == 0xC7u) && (g_cps1.sound_rom[0x13C2] == 0x13u) && (g_cps1.sound_opcodes[0x13C3] == 0x29u) && (g_cps1.sound_opcodes[0x13C4] == 0xC3u) && (g_cps1.sound_rom[0x13C5] == 0xBFu) && (g_cps1.sound_rom[0x13C6] == 0x13u));
}

void cps1_qsound_run_cycles(int z80_cycles) {
	z80_run_cycles(z80_cycles);
}

void cps1_qsound_end_frame(void) {
	qsound_flush_pending();
}

void cps1_qsound_fill_audio(int16_t* out, int frames) {
	if ((out == NULL) || (frames <= 0)) {
		return;
	}
	qsound_flush_pending();
	if (!qsound_have_resampler) {
		int16_t l = 0;
		int16_t r = 0;

		if (qsound_ring_pop(&l, &r)) {
			qsound_prev_l = l;
			qsound_prev_r = r;
		}
		if (qsound_ring_pop(&l, &r)) {
			qsound_next_l = l;
			qsound_next_r = r;
		} else {
			qsound_next_l = qsound_prev_l;
			qsound_next_r = qsound_prev_r;
		}
		qsound_have_resampler = 1;
		qsound_resample_frac = 0;
	}
	for (int i = 0; i < frames; i++) {
		int32_t dl = (int32_t)qsound_next_l - (int32_t)qsound_prev_l;
		int32_t dr = (int32_t)qsound_next_r - (int32_t)qsound_prev_r;
		int32_t frac = (int32_t)(qsound_resample_frac >> 16);
		int32_t out_l = (int32_t)qsound_prev_l + ((dl * frac) >> 16);
		int32_t out_r = (int32_t)qsound_prev_r + ((dr * frac) >> 16);
		uint64_t next_frac = (uint64_t)qsound_resample_frac + CPS1_AUDIO_RESAMPLE_STEP;

		out[i * 2] = (int16_t)out_l;
		out[i * 2 + 1] = (int16_t)out_r;
		if (next_frac >= 0x100000000ull) {
			int16_t l = qsound_next_l;
			int16_t r = qsound_next_r;

			next_frac -= 0x100000000ull;
			qsound_prev_l = qsound_next_l;
			qsound_prev_r = qsound_next_r;
			if (!qsound_ring_pop(&l, &r)) {
				qsound_next_l = qsound_prev_l;
				qsound_next_r = qsound_prev_r;
			} else {
				qsound_next_l = l;
				qsound_next_r = r;
			}
		}
		qsound_resample_frac = (uint32_t)next_frac;
	}
}
