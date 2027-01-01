/*
 * SPC700 CPU core, APU ports/timers and time-domain sync.
 *
 * Ownership: everything below lives inside g_snes.apu (no other global
 * state). The file provides spc_reset(), apu_sync(), apu_port_read() and
 * apu_port_write() from snes_machine.h.
 *
 * Timing model:
 *   - Every SPC memory access / internal idle consumes exactly one SPC
 *     cycle (the classic blargg/lakesnes access-count model, which matches
 *     the documented per-opcode cycle counts).
 *   - apu_tick_cycle() converts pending master cycles into SPC cycles:
 *     g_snes.apu.spc_acc accumulates (master delta * SNES_SPC_CLOCK); one
 *     SPC cycle costs SNES_MASTER_CLOCK units of that accumulator, so
 *     floor(acc / SNES_MASTER_CLOCK) SPC cycles are produced with no
 *     long-term drift against g_snes.master_time. The accumulator doubles
 *     as the execution budget: instruction execution stops as soon as less
 *     than one full SPC cycle is left (the tail of the last instruction is
 *     executed but not ticked - it is prepaid by the next sync).
 *   - dsp_run(1) and the timers are advanced once per ticked cycle. The
 *     DSP's internal 32-cycle sample accumulator makes this exactly
 *     equivalent to calling dsp_run() with whole instruction lengths.
 *
 * Timers ($FA-$FF), hardware behaviour (fullsnes + snes9x + bsnes):
 *   stage1 (timer_pre): prescaler, /128 for timer 0/1 (8 kHz), /16 for
 *   timer 2 (64 kHz); free running, not reset by the enable bits.
 *   stage2 (timer_cnt): 8-bit counter compared against the TnDIV target
 *   written to $FA-$FC (target 0 == divide by 256); wraps at 256.
 *   stage3: the 4-bit counter returned by $FD/$FE/$FF (fullsnes: bits 0-3
 *   increment, bits 4-7 always zero), read-and-clear. The struct has no
 *   dedicated stage3 field, so it is packed into spare bits: timer 0 in
 *   control bits 3-6, timer 1 in aux_port bits 0-3, timer 2 in aux_port
 *   bits 4-7. aux_port is safe to repurpose: $F3 is a direct window to the
 *   DSP registers (snes9x and bsnes do not latch it either), and reads of
 *   $F1 are write-only (return 0x00), so no software can observe this.
 *
 * Not modelled (documented approximations):
 *   - SPC700 interrupts: the S-SMP has no interrupt sources on the SNES,
 *     so EI/DI/RETI keep their flag semantics but nothing can fire. WAIT
 *     (SLEEP) therefore behaves like STOP: it halts until reset, while
 *     apu_sync() keeps advancing time, DSP and timers.
 *   - $F1 bit 4/5 (audio I/O port clear) are no-ops per project contract;
 *     $F1 bit 3 clears the CPU->SPC port latches as specified.
 *   - $F8/$F9 (AUXIO) reads return ARAM contents instead of a separate
 *     output latch; both are unused on the SNES.
 *   - The SPC's view of the ports is hardware-accurate: $F4-$F7 reads see
 *     the CPU->SPC latches, writes go to the SPC->CPU latches (and ARAM).
 */

#include "snes_machine.h"

#if defined(__GNUC__) && !defined(_MSC_VER) && defined(_EE)
	#define SPC_COLD_ATTR __attribute__((optimize("Os")))
#else
	#define SPC_COLD_ATTR
#endif

uint32_t snes_prof_dsp;
static inline uint32_t spc_prof_cycles(void);
static void apu_flush_dsp_to(uint32_t total);

/* PSW flags (bit layout matches the SPC700 PSW register). */
#define SPC_C 0x01u
#define SPC_Z 0x02u
#define SPC_I 0x04u
#define SPC_H 0x08u
#define SPC_B 0x10u
#define SPC_P 0x20u
#define SPC_V 0x40u
#define SPC_N 0x80u

/* 64-byte IPL boot ROM (from snes9x apu/smp/iplrom.cpp). */
static const uint8_t spc_ipl_rom[64] = {
	/*ffc0*/ 0xcd, 0xef, /* mov   x,#$ef        */
	/*ffc2*/ 0xbd, /* mov   sp,x          */
	/*ffc3*/ 0xe8, 0x00, /* mov   a,#$00        */
	/*ffc5*/ 0xc6, /* mov   (x),a         */
	/*ffc6*/ 0x1d, /* dec   x             */
	/*ffc7*/ 0xd0, 0xfc, /* bne   $ffc5         */
	/*ffc9*/ 0x8f, 0xaa, 0xf4, /* mov   $f4,#$aa      */
	/*ffcc*/ 0x8f, 0xbb, 0xf5, /* mov   $f5,#$bb      */
	/*ffcf*/ 0x78, 0xcc, 0xf4, /* cmp   $f4,#$cc      */
	/*ffd2*/ 0xd0, 0xfb, /* bne   $ffcf         */
	/*ffd4*/ 0x2f, 0x19, /* bra   $ffef         */
	/*ffd6*/ 0xeb, 0xf4, /* mov   y,$f4         */
	/*ffd8*/ 0xd0, 0xfc, /* bne   $ffd6         */
	/*ffda*/ 0x7e, 0xf4, /* cmp   y,$f4         */
	/*ffdc*/ 0xd0, 0x0b, /* bne   $ffe9         */
	/*ffde*/ 0xe4, 0xf5, /* mov   a,$f5         */
	/*ffe0*/ 0xcb, 0xf4, /* mov   $f4,y         */
	/*ffe2*/ 0xd7, 0x00, /* mov   ($00)+y,a     */
	/*ffe4*/ 0xfc, /* inc   y             */
	/*ffe5*/ 0xd0, 0xf3, /* bne   $ffda         */
	/*ffe7*/ 0xab, 0x01, /* inc   $01           */
	/*ffe9*/ 0x10, 0xef, /* bpl   $ffda         */
	/*ffeb*/ 0x7e, 0xf4, /* cmp   y,$f4         */
	/*ffed*/ 0x10, 0xeb, /* bpl   $ffda         */
	/*ffef*/ 0xba, 0xf6, /* movw  ya,$f6        */
	/*fff1*/ 0xda, 0x00, /* movw  $00,ya        */
	/*fff3*/ 0xba, 0xf4, /* movw  ya,$f4        */
	/*fff5*/ 0xc4, 0xf4, /* mov   $f4,a         */
	/*fff7*/ 0xdd, /* mov   a,y           */
	/*fff8*/ 0x5d, /* mov   x,a           */
	/*fff9*/ 0xd0, 0xdb, /* bne   $ffd6         */
	/*fffb*/ 0x1f, 0x00, 0x00, /* jmp   ($0000+x)     */
	/*fffe*/ 0xc0, 0xff /* reset vector        */
};

/* ---------------------------------------------------------------------- */
/* Cycle accounting and timers                                             */
/* ---------------------------------------------------------------------- */

/* Advances the timers lazily from apu->timer_pos up to apu->spc_total.
 * Only timer register accesses and writes need the exact counter values, so
 * the hot per-cycle path just increments spc_total. */
static void apu_timers_sync(void) {
	SnesApu* apu = &g_snes.apu;
	uint32_t target = apu->spc_total;
	uint32_t delta = target - apu->timer_pos;
	int n;

	if (delta == 0) {
		return;
	}
	apu->timer_pos = target;

	for (n = 0; n < 3; n++) {
		uint32_t lim = (n == 2) ? 16u : 128u;
		uint32_t tt = delta + apu->timer_pre[n];
		uint32_t steps = tt / lim;
		uint32_t wraps = 0;

		apu->timer_pre[n] = (uint8_t)(tt - steps * lim);
		if (steps == 0 || (apu->control & (1u << n)) == 0) {
			continue;
		}
		{
			uint32_t div = apu->timer_div[n];
			uint32_t c = apu->timer_cnt[n];

			if (div == 0) {
				uint32_t total = c + steps;

				wraps = total / 256u;
				apu->timer_cnt[n] = (uint8_t)(total & 255u);
			} else {
				uint32_t dist = (c <= div) ? (div - c) : (256u - c + div);

				if (steps < dist) {
					apu->timer_cnt[n] = (uint8_t)(c + steps);
					continue;
				}
				steps -= dist;
				wraps = 1u + steps / div;
				apu->timer_cnt[n] = (uint8_t)(steps % div);
			}
		}
		if (wraps) {
			uint32_t nib = wraps & 15u;

			if (n == 0) {
				uint32_t cur = (apu->control >> 3) & 0x0Fu;

				apu->control = (uint8_t)((apu->control & 0x87u) | (((cur + nib) & 0x0Fu) << 3));
			} else if (n == 1) {
				uint32_t cur = apu->aux_port & 0x0Fu;

				apu->aux_port = (uint8_t)((apu->aux_port & 0xF0u) | ((cur + nib) & 0x0Fu));
			} else {
				uint32_t cur = (apu->aux_port >> 4) & 0x0Fu;

				apu->aux_port = (uint8_t)((apu->aux_port & 0x0Fu) | (((cur + nib) & 0x0Fu) << 4));
			}
		}
	}
}

/* Consumes one SPC cycle from the pending-master-cycle accumulator.  Does
 * nothing when less than one full SPC cycle is pending (fractional time
 * stays in spc_acc).  The DSP is advanced in one batch per apu_sync() call
 * through dsp_pending and the timers advance lazily in apu_timers_sync(). */
static SNES_ALWAYSINLINE void apu_tick_cycle(void) {
	SnesApu* apu = &g_snes.apu;

	/* Count the access unconditionally; spc_exec_one() clamps the
	 * overrun past zero at the instruction boundary (matches the old
	 * "last instruction runs unticked tail" behaviour). */
	apu->spc_budget--;
	apu->spc_total++;
}

/* ---------------------------------------------------------------------- */
/* Memory and SPC I/O ($F0-$FF)                                            */
/* ---------------------------------------------------------------------- */

static SNES_NOINLINE uint8_t spc_io_read(uint16_t addr) {
	SnesApu* apu = &g_snes.apu;

	if (addr >= 0x00FAu && addr <= 0x00FFu) {
		apu_timers_sync();
	}
	switch (addr) {
		case 0x00F0:
			return 0x00u; /* TEST: write-only */
		case 0x00F1:
			return 0x00u; /* CONTROL: write-only */
		case 0x00F2:
			return (uint8_t)(apu->dsp_addr & 0x7Fu); /* bit 7 reads as 0 */
		case 0x00F3:
			apu_flush_dsp_to(apu->dsp_sync_start);
			return dsp_read(apu->dsp_addr);
		case 0x00F4:
		case 0x00F5:
		case 0x00F6:
		case 0x00F7:
			return apu->cpu_to_spc[addr - 0x00F4];
		case 0x00F8:
		case 0x00F9:
			return apu->ram[addr]; /* AUXIO: no separate latch modelled */
		case 0x00FA:
		case 0x00FB:
		case 0x00FC:
			return 0x00u; /* TnDIV: write-only */
		case 0x00FD: {
			uint8_t value = (uint8_t)((apu->control >> 3) & 0x0Fu);
			apu->control = (uint8_t)(apu->control & ~0x78u);
			return value;
		}
		case 0x00FE: {
			uint8_t value = (uint8_t)(apu->aux_port & 0x0Fu);
			apu->aux_port = (uint8_t)(apu->aux_port & ~0x0Fu);
			return value;
		}
		case 0x00FF: {
			uint8_t value = (uint8_t)((apu->aux_port >> 4) & 0x0Fu);
			apu->aux_port = (uint8_t)(apu->aux_port & ~0xF0u);
			return value;
		}
		default:
			return 0x00u;
	}
}

static SNES_NOINLINE void spc_io_write(uint16_t addr, uint8_t value) {
	SnesApu* apu = &g_snes.apu;

	if ((addr == 0x00F1u) || (addr >= 0x00FAu && addr <= 0x00FCu)) {
		apu_timers_sync();
	}
	switch (addr) {
		case 0x00F0:
			break; /* TEST: ignored (no wait-state control on SNES) */
		case 0x00F1: {
			int n;

			for (n = 0; n < 3; n++) {
				/* 0->1 enable edge resets stage2/stage3 */
				if (((value >> n) & 1u) && (apu->control & (1u << n)) == 0) {
					apu->timer_cnt[n] = 0;
					if (n == 0) {
						apu->control = (uint8_t)(apu->control & ~0x78u);
					} else if (n == 1) {
						apu->aux_port = (uint8_t)(apu->aux_port & ~0x0Fu);
					} else {
						apu->aux_port = (uint8_t)(apu->aux_port & ~0xF0u);
					}
				}
			}
			if (value & 0x08u) {
				/* port clear: wipes the CPU->SPC latches */
				apu->cpu_to_spc[0] = 0;
				apu->cpu_to_spc[1] = 0;
				apu->cpu_to_spc[2] = 0;
				apu->cpu_to_spc[3] = 0;
			}
			/* bits 4/5 (audio I/O clear): no-ops per project contract */
			apu->control = (uint8_t)((apu->control & 0x78u) | (value & 0x87u));
			apu->ipl_enable = (uint8_t)((value >> 7) & 1u);
			break;
		}
		case 0x00F2:
			apu->dsp_addr = value;
			break;
		case 0x00F3:
			/* registers $80-$FF are read-only mirrors */
			if ((apu->dsp_addr & 0x80u) == 0) {
				apu_flush_dsp_to(apu->dsp_sync_start);
				dsp_write(apu->dsp_addr, value);
				apu->dsp_dirty = 1;
			}
			break;
		case 0x00F4:
		case 0x00F5:
		case 0x00F6:
		case 0x00F7:
			apu->spc_to_cpu[addr - 0x00F4] = value;
			break;
		case 0x00F8:
		case 0x00F9:
			break; /* value still lands in ARAM (handled by caller) */
		case 0x00FA:
			apu->timer_div[0] = value;
			break;
		case 0x00FB:
			apu->timer_div[1] = value;
			break;
		case 0x00FC:
			apu->timer_div[2] = value;
			break;
		default:
			break; /* $FD-$FF are read-only */
	}
}

static SNES_ALWAYSINLINE uint8_t spc_read(uint16_t addr) {
	SnesApu* apu = &g_snes.apu;

	apu_tick_cycle(); /* one SPC cycle per access */
	if ((addr & 0xFFF0u) == 0x00F0u) {
		return spc_io_read(addr);
	}
	if (addr >= 0xFFC0u && apu->ipl_enable) {
		return spc_ipl_rom[addr - 0xFFC0u];
	}
	return apu->ram[addr];
}

static SNES_ALWAYSINLINE void spc_write(uint16_t addr, uint8_t value) {
	SnesApu* apu = &g_snes.apu;

	apu_tick_cycle(); /* one SPC cycle per access */
	if ((addr & 0xFFF0u) == 0x00F0u) {
		spc_io_write(addr, value);
	}
	apu->ram[addr] = value; /* all writes go to RAM, even I/O writes */
}

static SNES_ALWAYSINLINE void spc_idle(void) {
	apu_tick_cycle(); /* internal cycle */
}

/* Out-of-line accessors used by the cold opcode interpreter so its code
 * stays compact; the hot opcode path keeps the always-inlined versions. */
static SNES_NOINLINE uint8_t spc_read_slow(uint16_t addr) {
	SnesApu* apu = &g_snes.apu;

	apu_tick_cycle();
	if ((addr & 0xFFF0u) == 0x00F0u) {
		return spc_io_read(addr);
	}
	if (addr >= 0xFFC0u && apu->ipl_enable) {
		return spc_ipl_rom[addr - 0xFFC0u];
	}
	return apu->ram[addr];
}

static SNES_NOINLINE void spc_write_slow(uint16_t addr, uint8_t value) {
	SnesApu* apu = &g_snes.apu;

	apu_tick_cycle();
	if ((addr & 0xFFF0u) == 0x00F0u) {
		spc_io_write(addr, value);
	}
	apu->ram[addr] = value;
}

/* ---------------------------------------------------------------------- */
/* Register helpers                                                        */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE void spc_setzn(uint8_t value) {
	SnesApu* apu = &g_snes.apu;

	apu->psw &= (uint8_t) ~(SPC_Z | SPC_N);
	if (value == 0) {
		apu->psw |= SPC_Z;
	}
	if (value & 0x80u) {
		apu->psw |= SPC_N;
	}
}

static SNES_ALWAYSINLINE void spc_branch(uint8_t offset, int taken) {
	SnesApu* apu = &g_snes.apu;

	/* the caller read the offset byte at pc without consuming it; the SPC
	 * fetches it (advancing PC) and then adds it to the address of the
	 * following instruction. */
	apu->pc++;
	if (taken) {
		spc_idle();
		spc_idle();
		apu->pc = (uint16_t)(apu->pc + (int8_t)offset);
	}
}

static SNES_FORCEINLINE void spc_push(uint8_t value) {
	SnesApu* apu = &g_snes.apu;

	spc_write((uint16_t)(0x0100u | apu->sp), value);
	apu->sp--;
}

static SNES_FORCEINLINE uint8_t spc_pop(void) {
	SnesApu* apu = &g_snes.apu;

	apu->sp++;
	return spc_read((uint16_t)(0x0100u | apu->sp));
}

static SNES_FORCEINLINE uint16_t spc_read2(uint16_t low_addr, uint16_t high_addr) {
	uint16_t low = spc_read(low_addr);

	return (uint16_t)(low | ((uint16_t)spc_read(high_addr) << 8));
}

/* ---------------------------------------------------------------------- */
/* Addressing modes (operand fetches are included in the cycle count)      */
/* ---------------------------------------------------------------------- */

static SNES_FORCEINLINE uint16_t adr_dp(void) {
	SnesApu* apu = &g_snes.apu;
	uint8_t offset = spc_read(apu->pc++);

	return (uint16_t)(offset | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
}

static SNES_FORCEINLINE uint16_t adr_abs(void) {
	SnesApu* apu = &g_snes.apu;
	uint16_t low = spc_read(apu->pc++);

	return (uint16_t)(low | ((uint16_t)spc_read(apu->pc++) << 8));
}

static SNES_FORCEINLINE uint16_t adr_ind(void) {
	SnesApu* apu = &g_snes.apu;

	spc_idle(); /* dummy read */
	return (uint16_t)(apu->x | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
}

static SNES_FORCEINLINE uint16_t adr_idx(void) {
	SnesApu* apu = &g_snes.apu;
	uint8_t pointer = spc_read(apu->pc++);
	uint16_t base = (uint16_t)(apu->psw & SPC_P ? 0x100u : 0x000u);
	uint8_t lo = (uint8_t)(pointer + apu->x);

	spc_idle();
	return spc_read2((uint16_t)(lo | base), (uint16_t)(((uint8_t)(lo + 1u)) | base));
}

static SNES_FORCEINLINE uint16_t adr_dpx(void) {
	SnesApu* apu = &g_snes.apu;
	uint8_t offset = spc_read(apu->pc++);

	spc_idle();
	return (uint16_t)(((uint8_t)(offset + apu->x)) | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
}

static SNES_FORCEINLINE uint16_t adr_dpy(void) {
	SnesApu* apu = &g_snes.apu;
	uint8_t offset = spc_read(apu->pc++);

	spc_idle();
	return (uint16_t)(((uint8_t)(offset + apu->y)) | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
}

static SNES_FORCEINLINE uint16_t adr_abx(void) {
	SnesApu* apu = &g_snes.apu;
	uint16_t base = adr_abs();

	spc_idle();
	return (uint16_t)(base + apu->x);
}

static SNES_FORCEINLINE uint16_t adr_aby(void) {
	SnesApu* apu = &g_snes.apu;
	uint16_t base = adr_abs();

	spc_idle();
	return (uint16_t)(base + apu->y);
}

static SNES_FORCEINLINE uint16_t adr_idy(void) {
	SnesApu* apu = &g_snes.apu;
	uint8_t pointer = spc_read(apu->pc++);
	uint16_t base = (uint16_t)(apu->psw & SPC_P ? 0x100u : 0x000u);
	uint16_t addr = spc_read2((uint16_t)(pointer | base), (uint16_t)(((uint8_t)(pointer + 1u)) | base));

	spc_idle();
	return (uint16_t)(addr + apu->y);
}

/* dp,dp / dp,#imm / (X),(Y): reads the source value, returns the
 * destination address. */
static SNES_FORCEINLINE uint16_t adr_dpdp(uint8_t* src) {
	SnesApu* apu = &g_snes.apu;
	uint8_t offset = spc_read(apu->pc++);

	*src = spc_read((uint16_t)(offset | ((apu->psw & SPC_P) ? 0x100u : 0x000u)));
	offset = spc_read(apu->pc++);
	return (uint16_t)(offset | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
}

static SNES_FORCEINLINE uint16_t adr_dpimm(uint8_t* src) {
	SnesApu* apu = &g_snes.apu;

	*src = spc_read(apu->pc++);
	{
		uint8_t offset = spc_read(apu->pc++);
		return (uint16_t)(offset | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
	}
}

static SNES_FORCEINLINE uint16_t adr_indind(uint8_t* src) {
	SnesApu* apu = &g_snes.apu;

	spc_idle(); /* dummy read */
	*src = spc_read((uint16_t)(apu->y | ((apu->psw & SPC_P) ? 0x100u : 0x000u)));
	return (uint16_t)(apu->x | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
}

/* abs.bit operations: returns the bit number, *adr the 13-bit address. */
static SNES_FORCEINLINE uint8_t adr_bit(uint16_t* adr) {
	SnesApu* apu = &g_snes.apu;
	uint16_t lo = spc_read(apu->pc++);
	uint16_t hi = spc_read(apu->pc++);
	uint16_t value = (uint16_t)(lo | (hi << 8));

	*adr = (uint16_t)(value & 0x1FFFu);
	return (uint8_t)(value >> 13);
}

/* Word operand in the direct page: returns the high address, *low the low. */
static SNES_FORCEINLINE uint16_t adr_dpword(uint16_t* low) {
	SnesApu* apu = &g_snes.apu;
	uint8_t offset = spc_read(apu->pc++);
	uint16_t base = (uint16_t)(apu->psw & SPC_P ? 0x100u : 0x000u);

	*low = (uint16_t)(offset | base);
	return (uint16_t)(((uint8_t)(offset + 1u)) | base);
}

static SNES_FORCEINLINE uint16_t adr_indp(void) {
	SnesApu* apu = &g_snes.apu;
	uint16_t addr = (uint16_t)(apu->x | ((apu->psw & SPC_P) ? 0x100u : 0x000u));

	spc_idle(); /* dummy read */
	apu->x++;
	return addr;
}

/* ---------------------------------------------------------------------- */
/* ALU operations                                                          */
/* ---------------------------------------------------------------------- */

static void spc_and(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	apu->a &= spc_read(adr);
	spc_setzn(apu->a);
}

static void spc_andm(uint16_t dst, uint8_t value) {
	uint8_t result = (uint8_t)(spc_read(dst) & value);

	spc_write(dst, result);
	spc_setzn(result);
}

static void spc_or(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	apu->a |= spc_read(adr);
	spc_setzn(apu->a);
}

static void spc_orm(uint16_t dst, uint8_t value) {
	uint8_t result = (uint8_t)(spc_read(dst) | value);

	spc_write(dst, result);
	spc_setzn(result);
}

static void spc_eor(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	apu->a ^= spc_read(adr);
	spc_setzn(apu->a);
}

static void spc_eorm(uint16_t dst, uint8_t value) {
	uint8_t result = (uint8_t)(spc_read(dst) ^ value);

	spc_write(dst, result);
	spc_setzn(result);
}

static void spc_adc(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	uint8_t value = spc_read(adr);
	int c = (apu->psw & SPC_C) ? 1 : 0;
	int result = apu->a + value + c;
	uint8_t psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C));

	if (((apu->a ^ value) & 0x80u) == 0 && ((apu->a ^ result) & 0x80u) != 0) {
		psw |= SPC_V;
	}
	if (((apu->a & 0x0Fu) + (value & 0x0Fu) + c) > 0x0F) {
		psw |= SPC_H;
	}
	if (result > 0xFF) {
		psw |= SPC_C;
	}
	apu->psw = psw;
	apu->a = (uint8_t)result;
	spc_setzn(apu->a);
}

static void spc_adcm(uint16_t dst, uint8_t value) {
	SnesApu* apu = &g_snes.apu;
	uint8_t apply_on = spc_read(dst);
	int c = (apu->psw & SPC_C) ? 1 : 0;
	int result = apply_on + value + c;
	uint8_t psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C));

	if (((apply_on ^ value) & 0x80u) == 0 && ((apply_on ^ result) & 0x80u) != 0) {
		psw |= SPC_V;
	}
	if (((apply_on & 0x0Fu) + (value & 0x0Fu) + c) > 0x0F) {
		psw |= SPC_H;
	}
	if (result > 0xFF) {
		psw |= SPC_C;
	}
	apu->psw = psw;
	spc_write(dst, (uint8_t)result);
	spc_setzn((uint8_t)result);
}

static void spc_sbc(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	uint8_t value = (uint8_t)(spc_read(adr) ^ 0xFFu);
	int c = (apu->psw & SPC_C) ? 1 : 0;
	int result = apu->a + value + c;
	uint8_t psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C));

	if (((apu->a ^ value) & 0x80u) == 0 && ((apu->a ^ result) & 0x80u) != 0) {
		psw |= SPC_V;
	}
	if (((apu->a & 0x0Fu) + (value & 0x0Fu) + c) > 0x0F) {
		psw |= SPC_H;
	}
	if (result > 0xFF) {
		psw |= SPC_C;
	}
	apu->psw = psw;
	apu->a = (uint8_t)result;
	spc_setzn(apu->a);
}

static void spc_sbcm(uint16_t dst, uint8_t value) {
	SnesApu* apu = &g_snes.apu;
	uint8_t apply_on = spc_read(dst);
	int c = (apu->psw & SPC_C) ? 1 : 0;
	int result = apply_on + (value ^ 0xFFu) + c;
	uint8_t psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C));

	if (((apply_on ^ (uint8_t)(value ^ 0xFFu)) & 0x80u) == 0 && ((apply_on ^ result) & 0x80u) != 0) {
		psw |= SPC_V;
	}
	if (((apply_on & 0x0Fu) + ((value ^ 0xFFu) & 0x0Fu) + c) > 0x0F) {
		psw |= SPC_H;
	}
	if (result > 0xFF) {
		psw |= SPC_C;
	}
	apu->psw = psw;
	spc_write(dst, (uint8_t)result);
	spc_setzn((uint8_t)result);
}

static void spc_cmp(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	int result = apu->a + (spc_read(adr) ^ 0xFFu) + 1;

	if (result > 0xFF) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	spc_setzn((uint8_t)result);
}

static void spc_cmpx(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	int result = apu->x + (spc_read(adr) ^ 0xFFu) + 1;

	if (result > 0xFF) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	spc_setzn((uint8_t)result);
}

static void spc_cmpy(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	int result = apu->y + (spc_read(adr) ^ 0xFFu) + 1;

	if (result > 0xFF) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	spc_setzn((uint8_t)result);
}

static void spc_cmpm(uint16_t dst, uint8_t value) {
	SnesApu* apu = &g_snes.apu;
	int result = spc_read(dst) + (value ^ 0xFFu) + 1;

	if (result > 0xFF) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	spc_idle();
	spc_setzn((uint8_t)result);
}

static void spc_mov(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	apu->a = spc_read(adr);
	spc_setzn(apu->a);
}

static void spc_movx(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	apu->x = spc_read(adr);
	spc_setzn(apu->x);
}

static void spc_movy(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	apu->y = spc_read(adr);
	spc_setzn(apu->y);
}

static void spc_movs(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	spc_read(adr); /* dummy read before write */
	spc_write(adr, apu->a);
}

static void spc_movsx(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	spc_read(adr);
	spc_write(adr, apu->x);
}

static void spc_movsy(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;

	spc_read(adr);
	spc_write(adr, apu->y);
}

static void spc_asl(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	uint8_t value = spc_read(adr);

	if (value & 0x80u) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	value = (uint8_t)(value << 1);
	spc_write(adr, value);
	spc_setzn(value);
}

static void spc_lsr(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	uint8_t value = spc_read(adr);

	if (value & 0x01u) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	value >>= 1;
	spc_write(adr, value);
	spc_setzn(value);
}

static void spc_rol(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	uint8_t value = spc_read(adr);
	int new_c = (value & 0x80u) ? 1 : 0;

	value = (uint8_t)((value << 1) | ((apu->psw & SPC_C) ? 1u : 0u));
	if (new_c) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	spc_write(adr, value);
	spc_setzn(value);
}

static void spc_ror(uint16_t adr) {
	SnesApu* apu = &g_snes.apu;
	uint8_t value = spc_read(adr);
	int new_c = (value & 0x01u) ? 1 : 0;

	value = (uint8_t)((value >> 1) | ((apu->psw & SPC_C) ? 0x80u : 0u));
	if (new_c) {
		apu->psw |= SPC_C;
	} else {
		apu->psw = (uint8_t)(apu->psw & ~SPC_C);
	}
	spc_write(adr, value);
	spc_setzn(value);
}

static void spc_inc(uint16_t adr) {
	uint8_t value = (uint8_t)(spc_read(adr) + 1u);

	spc_write(adr, value);
	spc_setzn(value);
}

static void spc_dec(uint16_t adr) {
	uint8_t value = (uint8_t)(spc_read(adr) - 1u);

	spc_write(adr, value);
	spc_setzn(value);
}

/* ---------------------------------------------------------------------- */
/* Instruction dispatch                                                    */
/* ---------------------------------------------------------------------- */

static SNES_NOINLINE SPC_COLD_ATTR void spc_exec_opcode_slow(uint8_t opcode) {
	SnesApu* apu = &g_snes.apu;

	switch (opcode) {
		case 0x00: /* nop */
			spc_idle();
			break;
		case 0x01:
		case 0x11:
		case 0x21:
		case 0x31:
		case 0x41:
		case 0x51:
		case 0x61:
		case 0x71:
		case 0x81:
		case 0x91:
		case 0xa1:
		case 0xb1:
		case 0xc1:
		case 0xd1:
		case 0xe1:
		case 0xf1: { /* tcall n */
			uint16_t vector;

			spc_idle();
			spc_idle();
			spc_push((uint8_t)(apu->pc >> 8));
			spc_push((uint8_t)apu->pc);
			spc_idle();
			vector = (uint16_t)(0xFFDEu - (uint16_t)(2u * (opcode >> 4)));
			apu->pc = spc_read2(vector, (uint16_t)(vector + 1));
			break;
		}
		case 0x02:
		case 0x22:
		case 0x42:
		case 0x62:
		case 0x82:
		case 0xa2:
		case 0xc2:
		case 0xe2: { /* set1 dp */
			uint16_t adr = adr_dp();

			spc_write_slow(adr, (uint8_t)(spc_read_slow(adr) | (1u << (opcode >> 5))));
			break;
		}
		case 0x12:
		case 0x32:
		case 0x52:
		case 0x72:
		case 0x92:
		case 0xb2:
		case 0xd2:
		case 0xf2: { /* clr1 dp */
			uint16_t adr = adr_dp();

			spc_write_slow(adr, (uint8_t)(spc_read_slow(adr) & ~(1u << (opcode >> 5))));
			break;
		}
		case 0x03:
		case 0x23:
		case 0x43:
		case 0x63:
		case 0x83:
		case 0xa3:
		case 0xc3:
		case 0xe3: { /* bbs dp,rel */
			uint8_t value = spc_read_slow(adr_dp());

			spc_idle();
			spc_branch(spc_read_slow(apu->pc), (value & (1u << (opcode >> 5))) != 0);
			break;
		}
		case 0x13:
		case 0x33:
		case 0x53:
		case 0x73:
		case 0x93:
		case 0xb3:
		case 0xd3:
		case 0xf3: { /* bbc dp,rel */
			uint8_t value = spc_read_slow(adr_dp());

			spc_idle();
			spc_branch(spc_read_slow(apu->pc), (value & (1u << (opcode >> 5))) == 0);
			break;
		}
		case 0x04:
			spc_or(adr_dp());
			break; /* or a,dp        */
		case 0x05:
			spc_or(adr_abs());
			break; /* or a,abs       */
		case 0x06:
			spc_or(adr_ind());
			break; /* or a,(x)       */
		case 0x07:
			spc_or(adr_idx());
			break; /* or a,(dp+x)    */
		case 0x08:
			spc_or(apu->pc++);
			break; /* or a,#imm      */
		case 0x09: { /* or dp,dp       */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_orm(dst, src);
			break;
		}
		case 0x0a: { /* or1 c,abs.bit  */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			if ((spc_read_slow(adr) >> bit) & 1u) {
				apu->psw |= SPC_C;
			}
			spc_idle();
			break;
		}
		case 0x0b:
			spc_asl(adr_dp());
			break; /* asl dp         */
		case 0x0c:
			spc_asl(adr_abs());
			break; /* asl abs        */
		case 0x0d: /* push psw       */
			spc_idle();
			spc_push(apu->psw);
			spc_idle();
			break;
		case 0x0e: { /* tset1 abs      */
			uint16_t adr = adr_abs();
			uint8_t value = spc_read_slow(adr);

			spc_read_slow(adr);
			spc_setzn((uint8_t)(apu->a + (value ^ 0xFFu) + 1));
			spc_write_slow(adr, (uint8_t)(value | apu->a));
			break;
		}
		case 0x0f: /* brk            */
			spc_idle();
			spc_push((uint8_t)(apu->pc >> 8));
			spc_push((uint8_t)apu->pc);
			spc_push(apu->psw);
			spc_idle();
			apu->psw = (uint8_t)((apu->psw & ~SPC_I) | SPC_B);
			apu->pc = spc_read2(0xFFDEu, 0xFFDFu);
			break;
		case 0x10:
			break;
		case 0x14:
			spc_or(adr_dpx());
			break; /* or a,dp+x      */
		case 0x15:
			spc_or(adr_abx());
			break; /* or a,abs+x     */
		case 0x16:
			spc_or(adr_aby());
			break; /* or a,abs+y     */
		case 0x17:
			spc_or(adr_idy());
			break; /* or a,(dp)+y    */
		case 0x18: { /* or dp,#imm     */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_orm(dst, src);
			break;
		}
		case 0x19: { /* or (x),(y)     */
			uint8_t src = 0;
			uint16_t dst = adr_indind(&src);

			spc_orm(dst, src);
			break;
		}
		case 0x1a: { /* decw dp        */
			uint16_t low = 0;
			uint16_t high = adr_dpword(&low);
			uint16_t value = (uint16_t)(spc_read_slow(low) - 1u);

			spc_write_slow(low, (uint8_t)value);
			value = (uint16_t)(value + ((uint16_t)spc_read_slow(high) << 8));
			spc_write_slow(high, (uint8_t)(value >> 8));
			if (value == 0) {
				apu->psw |= SPC_Z;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_Z);
			}
			if (value & 0x8000u) {
				apu->psw |= SPC_N;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_N);
			}
			break;
		}
		case 0x1b:
			spc_asl(adr_dpx());
			break; /* asl dp+x       */
		case 0x1c: /* asl a          */
			break;
		case 0x1d: /* dec x          */
			break;
		case 0x1e:
			spc_cmpx(adr_abs());
			break; /* cmp x,abs      */
		case 0x1f: { /* jmp (abs+x)    */
			uint16_t base = adr_abs();

			spc_idle();
			apu->pc = spc_read2((uint16_t)(base + apu->x), (uint16_t)(base + apu->x + 1));
			break;
		}
		case 0x20: /* clrp           */
			spc_idle();
			apu->psw = (uint8_t)(apu->psw & ~SPC_P);
			break;
		case 0x24:
			spc_and(adr_dp());
			break; /* and a,dp       */
		case 0x25:
			spc_and(adr_abs());
			break; /* and a,abs      */
		case 0x26:
			spc_and(adr_ind());
			break; /* and a,(x)      */
		case 0x27:
			spc_and(adr_idx());
			break; /* and a,(dp+x)   */
		case 0x28:
			spc_and(apu->pc++);
			break; /* and a,#imm     */
		case 0x29: { /* and dp,dp      */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_andm(dst, src);
			break;
		}
		case 0x2a: { /* or1 c,~abs.bit */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			if (((spc_read_slow(adr) >> bit) & 1u) == 0) {
				apu->psw |= SPC_C;
			}
			spc_idle();
			break;
		}
		case 0x2b:
			spc_rol(adr_dp());
			break; /* rol dp         */
		case 0x2c:
			spc_rol(adr_abs());
			break; /* rol abs        */
		case 0x2d: /* push a         */
			spc_idle();
			spc_push(apu->a);
			spc_idle();
			break;
		case 0x2e: { /* cbne dp,rel    */
			uint8_t value = spc_read_slow(adr_dp());

			spc_idle();
			spc_branch(spc_read_slow(apu->pc), (uint8_t)(apu->a + (value ^ 0xFFu) + 1) != 0);
			break;
		}
		case 0x2f:
			break;
		case 0x30:
			break;
		case 0x34:
			spc_and(adr_dpx());
			break; /* and a,dp+x     */
		case 0x35:
			spc_and(adr_abx());
			break; /* and a,abs+x    */
		case 0x36:
			spc_and(adr_aby());
			break; /* and a,abs+y    */
		case 0x37:
			spc_and(adr_idy());
			break; /* and a,(dp)+y   */
		case 0x38: { /* and dp,#imm    */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_andm(dst, src);
			break;
		}
		case 0x39: { /* and (x),(y)    */
			uint8_t src = 0;
			uint16_t dst = adr_indind(&src);

			spc_andm(dst, src);
			break;
		}
		case 0x3a: { /* incw dp        */
			uint16_t low = 0;
			uint16_t high = adr_dpword(&low);
			uint16_t value = (uint16_t)(spc_read_slow(low) + 1u);

			spc_write_slow(low, (uint8_t)value);
			value = (uint16_t)(value + ((uint16_t)spc_read_slow(high) << 8));
			spc_write_slow(high, (uint8_t)(value >> 8));
			if (value == 0) {
				apu->psw |= SPC_Z;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_Z);
			}
			if (value & 0x8000u) {
				apu->psw |= SPC_N;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_N);
			}
			break;
		}
		case 0x3b:
			spc_rol(adr_dpx());
			break; /* rol dp+x       */
		case 0x3c: /* rol a          */
			break;
		case 0x3d: /* inc x          */
			break;
		case 0x3e:
			spc_cmpx(adr_dp());
			break; /* cmp x,dp       */
		case 0x3f: { /* call abs */
			break;
		}
		case 0x40: /* setp           */
			spc_idle();
			apu->psw |= SPC_P;
			break;
		case 0x44:
			spc_eor(adr_dp());
			break; /* eor a,dp       */
		case 0x45:
			spc_eor(adr_abs());
			break; /* eor a,abs      */
		case 0x46:
			spc_eor(adr_ind());
			break; /* eor a,(x)      */
		case 0x47:
			spc_eor(adr_idx());
			break; /* eor a,(dp+x)   */
		case 0x48:
			spc_eor(apu->pc++);
			break; /* eor a,#imm     */
		case 0x49: { /* eor dp,dp      */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_eorm(dst, src);
			break;
		}
		case 0x4a: { /* and1 c,abs.bit */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			if (((spc_read_slow(adr) >> bit) & 1u) == 0) {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			break;
		}
		case 0x4b:
			break;
		case 0x4c:
			spc_lsr(adr_abs());
			break; /* lsr abs        */
		case 0x4d: /* push x         */
			spc_idle();
			spc_push(apu->x);
			spc_idle();
			break;
		case 0x4e: { /* tclr1 abs      */
			uint16_t adr = adr_abs();
			uint8_t value = spc_read_slow(adr);

			spc_read_slow(adr);
			spc_setzn((uint8_t)(apu->a + (value ^ 0xFFu) + 1));
			spc_write_slow(adr, (uint8_t)(value & ~apu->a));
			break;
		}
		case 0x4f: { /* pcall dp       */
			uint8_t dst = spc_read_slow(apu->pc);

			spc_idle();
			spc_push((uint8_t)(apu->pc >> 8));
			spc_push((uint8_t)apu->pc);
			spc_idle();
			apu->pc = (uint16_t)(0xFF00u | dst);
			break;
		}
		case 0x50:
			break;
		case 0x54:
			spc_eor(adr_dpx());
			break; /* eor a,dp+x     */
		case 0x55:
			spc_eor(adr_abx());
			break; /* eor a,abs+x    */
		case 0x56:
			spc_eor(adr_aby());
			break; /* eor a,abs+y    */
		case 0x57:
			spc_eor(adr_idy());
			break; /* eor a,(dp)+y   */
		case 0x58: { /* eor dp,#imm    */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_eorm(dst, src);
			break;
		}
		case 0x59: { /* eor (x),(y)    */
			uint8_t src = 0;
			uint16_t dst = adr_indind(&src);

			spc_eorm(dst, src);
			break;
		}
		case 0x5a: { /* cmpw dp        */
			uint16_t low = 0;
			uint16_t high = adr_dpword(&low);
			uint16_t value = (uint16_t)(spc_read2(low, high) ^ 0xFFFFu);
			uint16_t ya = (uint16_t)(apu->a | ((uint16_t)apu->y << 8));
			int result = ya + value + 1;

			if (result > 0xFFFF) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			if ((result & 0xFFFF) == 0) {
				apu->psw |= SPC_Z;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_Z);
			}
			if (result & 0x8000) {
				apu->psw |= SPC_N;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_N);
			}
			break;
		}
		case 0x5b:
			spc_lsr(adr_dpx());
			break; /* lsr dp+x       */
		case 0x5c: /* lsr a          */
			break;
		case 0x5d: /* mov x,a        */
			spc_idle();
			apu->x = apu->a;
			spc_setzn(apu->x);
			break;
		case 0x5e:
			break;
		case 0x5f:
			apu->pc = adr_abs();
			break; /* jmp abs        */
		case 0x60: /* clrc           */
			break;
		case 0x64:
			spc_cmp(adr_dp());
			break; /* cmp a,dp       */
		case 0x65:
			spc_cmp(adr_abs());
			break; /* cmp a,abs      */
		case 0x66:
			spc_cmp(adr_ind());
			break; /* cmp a,(x)      */
		case 0x67:
			spc_cmp(adr_idx());
			break; /* cmp a,(dp+x)   */
		case 0x68:
			break;
		case 0x69: { /* cmp dp,dp      */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_cmpm(dst, src);
			break;
		}
		case 0x6a: { /* and1 c,~abs.bit */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			if (((spc_read_slow(adr) >> bit) & 1u) != 0) {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			break;
		}
		case 0x6b:
			spc_ror(adr_dp());
			break; /* ror dp         */
		case 0x6c:
			spc_ror(adr_abs());
			break; /* ror abs        */
		case 0x6d: /* push y         */
			spc_idle();
			spc_push(apu->y);
			spc_idle();
			break;
		case 0x6e: { /* dbnz dp,rel    */
			uint16_t adr = adr_dp();
			uint8_t value = (uint8_t)(spc_read_slow(adr) - 1u);

			spc_write_slow(adr, value);
			spc_branch(spc_read_slow(apu->pc), value != 0);
			break;
		}
		case 0x6f: { /* ret */
			break;
		}
		case 0x70:
			break;
		case 0x74:
			spc_cmp(adr_dpx());
			break; /* cmp a,dp+x     */
		case 0x75:
			spc_cmp(adr_abx());
			break; /* cmp a,abs+x    */
		case 0x76:
			spc_cmp(adr_aby());
			break; /* cmp a,abs+y    */
		case 0x77:
			spc_cmp(adr_idy());
			break; /* cmp a,(dp)+y   */
		case 0x78: { /* cmp dp,#imm    */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_cmpm(dst, src);
			break;
		}
		case 0x79: { /* cmp (x),(y)    */
			uint8_t src = 0;
			uint16_t dst = adr_indind(&src);

			spc_cmpm(dst, src);
			break;
		}
		case 0x7a: { /* addw dp        */
			uint16_t low = 0;
			uint16_t high = adr_dpword(&low);
			uint8_t low_value = spc_read_slow(low);
			uint16_t value;
			uint16_t ya;
			int result;
			uint8_t psw;

			spc_idle();
			value = (uint16_t)(low_value | ((uint16_t)spc_read_slow(high) << 8));
			ya = (uint16_t)(apu->a | ((uint16_t)apu->y << 8));
			result = ya + value;
			psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C | SPC_Z | SPC_N));
			if ((ya & 0x8000u) == (value & 0x8000u) && (value & 0x8000u) != ((uint16_t)result & 0x8000u)) {
				psw |= SPC_V;
			}
			if (((ya & 0x0FFFu) + (value & 0x0FFFu)) > 0x0FFFu) {
				psw |= SPC_H;
			}
			if (result > 0xFFFF) {
				psw |= SPC_C;
			}
			if ((result & 0xFFFF) == 0) {
				psw |= SPC_Z;
			}
			if (result & 0x8000) {
				psw |= SPC_N;
			}
			apu->psw = psw;
			apu->a = (uint8_t)result;
			apu->y = (uint8_t)(result >> 8);
			break;
		}
		case 0x7b:
			spc_ror(adr_dpx());
			break; /* ror dp+x       */
		case 0x7c: /* ror a          */
			break;
		case 0x7d: /* mov a,x        */
			break;
		case 0x7e:
			spc_cmpy(adr_dp());
			break; /* cmp y,dp       */
		case 0x7f: /* reti           */
			spc_idle();
			spc_idle();
			apu->psw = spc_pop();
			{
				uint8_t low = spc_pop();

				apu->pc = (uint16_t)(low | ((uint16_t)spc_pop() << 8));
			}
			break;
		case 0x80: /* setc           */
			break;
		case 0x84:
			spc_adc(adr_dp());
			break; /* adc a,dp       */
		case 0x85:
			spc_adc(adr_abs());
			break; /* adc a,abs      */
		case 0x86:
			spc_adc(adr_ind());
			break; /* adc a,(x)      */
		case 0x87:
			spc_adc(adr_idx());
			break; /* adc a,(dp+x)   */
		case 0x88:
			spc_adc(apu->pc++);
			break; /* adc a,#imm     */
		case 0x89: { /* adc dp,dp      */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_adcm(dst, src);
			break;
		}
		case 0x8a: { /* eor1 c,abs.bit */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			if ((spc_read_slow(adr) >> bit) & 1u) {
				apu->psw ^= SPC_C;
			}
			spc_idle();
			break;
		}
		case 0x8b:
			spc_dec(adr_dp());
			break; /* dec dp         */
		case 0x8c:
			spc_dec(adr_abs());
			break; /* dec abs        */
		case 0x8d:
			break;
		case 0x8e: /* pop psw        */
			spc_idle();
			spc_idle();
			apu->psw = spc_pop();
			break;
		case 0x8f: { /* mov dp,#imm    */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_read_slow(dst);
			spc_write_slow(dst, src);
			break;
		}
		case 0x90:
			break;
		case 0x94:
			spc_adc(adr_dpx());
			break; /* adc a,dp+x     */
		case 0x95:
			spc_adc(adr_abx());
			break; /* adc a,abs+x    */
		case 0x96:
			spc_adc(adr_aby());
			break; /* adc a,abs+y    */
		case 0x97:
			spc_adc(adr_idy());
			break; /* adc a,(dp)+y   */
		case 0x98: { /* adc dp,#imm    */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_adcm(dst, src);
			break;
		}
		case 0x99: { /* adc (x),(y)    */
			uint8_t src = 0;
			uint16_t dst = adr_indind(&src);

			spc_adcm(dst, src);
			break;
		}
		case 0x9a: { /* subw dp        */
			uint16_t low = 0;
			uint16_t high = adr_dpword(&low);
			uint8_t low_value = spc_read_slow(low);
			uint16_t value;
			uint16_t ya;
			int result;
			uint8_t psw;

			spc_idle();
			value = (uint16_t)((low_value | ((uint16_t)spc_read_slow(high) << 8)) ^ 0xFFFFu);
			ya = (uint16_t)(apu->a | ((uint16_t)apu->y << 8));
			result = ya + value + 1;
			psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C | SPC_Z | SPC_N));
			if ((ya & 0x8000u) == (value & 0x8000u) && (value & 0x8000u) != ((uint16_t)result & 0x8000u)) {
				psw |= SPC_V;
			}
			if (((ya & 0x0FFFu) + (value & 0x0FFFu) + 1u) > 0x0FFFu) {
				psw |= SPC_H;
			}
			if (result > 0xFFFF) {
				psw |= SPC_C;
			}
			if ((result & 0xFFFF) == 0) {
				psw |= SPC_Z;
			}
			if (result & 0x8000) {
				psw |= SPC_N;
			}
			apu->psw = psw;
			apu->a = (uint8_t)result;
			apu->y = (uint8_t)(result >> 8);
			break;
		}
		case 0x9b:
			spc_dec(adr_dpx());
			break; /* dec dp+x       */
		case 0x9c: /* dec a          */
			spc_idle();
			apu->a--;
			spc_setzn(apu->a);
			break;
		case 0x9d: /* mov x,sp       */
			spc_idle();
			apu->x = apu->sp;
			spc_setzn(apu->x);
			break;
		case 0x9e: { /* div ya,x       */
			int ya;
			int x;
			int h;

			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			h = ((apu->x & 0x0Fu) <= (apu->y & 0x0Fu)) ? 1 : 0;
			ya = ((int)apu->y << 8) | apu->a;
			x = apu->x << 9;
			{
				int i;

				for (i = 0; i < 9; i++) {
					ya <<= 1;
					ya = (ya & 0x20000) ? ((ya & 0x1FFFF) | 1) : (ya & 0x1FFFF);
					if (ya >= x) {
						ya ^= 1;
					}
					if (ya & 1) {
						ya -= x;
					}
					ya &= 0x1FFFF;
				}
			}
			apu->y = (uint8_t)(ya >> 9);
			if (ya & 0x100) {
				apu->psw |= SPC_V;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_V);
			}
			apu->a = (uint8_t)ya;
			if (h) {
				apu->psw |= SPC_H;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_H);
			}
			spc_setzn(apu->a);
			break;
		}
		case 0x9f: /* xcn            */
			spc_idle();
			spc_idle();
			spc_idle();
			spc_idle();
			apu->a = (uint8_t)((apu->a >> 4) | (apu->a << 4));
			spc_setzn(apu->a);
			break;
		case 0xa0: /* ei             */
			spc_idle();
			spc_idle();
			apu->psw |= SPC_I;
			break;
		case 0xa4:
			spc_sbc(adr_dp());
			break; /* sbc a,dp       */
		case 0xa5:
			spc_sbc(adr_abs());
			break; /* sbc a,abs      */
		case 0xa6:
			spc_sbc(adr_ind());
			break; /* sbc a,(x)      */
		case 0xa7:
			spc_sbc(adr_idx());
			break; /* sbc a,(dp+x)   */
		case 0xa8:
			spc_sbc(apu->pc++);
			break; /* sbc a,#imm     */
		case 0xa9: { /* sbc dp,dp      */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_sbcm(dst, src);
			break;
		}
		case 0xaa: { /* mov1 c,abs.bit */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			if ((spc_read_slow(adr) >> bit) & 1u) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			break;
		}
		case 0xab:
			spc_inc(adr_dp());
			break; /* inc dp         */
		case 0xac:
			spc_inc(adr_abs());
			break; /* inc abs        */
		case 0xad:
			spc_cmpy(apu->pc++);
			break; /* cmp y,#imm     */
		case 0xae: /* pop a          */
			spc_idle();
			spc_idle();
			apu->a = spc_pop();
			break;
		case 0xaf: { /* mov (x)+,a     */
			uint16_t adr = adr_indp();

			spc_idle();
			spc_write_slow(adr, apu->a);
			break;
		}
		case 0xb0:
			break;
		case 0xb4:
			spc_sbc(adr_dpx());
			break; /* sbc a,dp+x     */
		case 0xb5:
			spc_sbc(adr_abx());
			break; /* sbc a,abs+x    */
		case 0xb6:
			spc_sbc(adr_aby());
			break; /* sbc a,abs+y    */
		case 0xb7:
			spc_sbc(adr_idy());
			break; /* sbc a,(dp)+y   */
		case 0xb8: { /* sbc dp,#imm    */
			uint8_t src = 0;
			uint16_t dst = adr_dpimm(&src);

			spc_sbcm(dst, src);
			break;
		}
		case 0xb9: { /* sbc (x),(y)    */
			uint8_t src = 0;
			uint16_t dst = adr_indind(&src);

			spc_sbcm(dst, src);
			break;
		}
		case 0xba: { /* movw ya,dp     */
			uint16_t low = 0;
			uint16_t high = adr_dpword(&low);
			uint8_t low_value = spc_read_slow(low);
			uint16_t value;

			spc_idle();
			value = (uint16_t)(low_value | ((uint16_t)spc_read_slow(high) << 8));
			apu->a = (uint8_t)value;
			apu->y = (uint8_t)(value >> 8);
			if (value == 0) {
				apu->psw |= SPC_Z;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_Z);
			}
			if (value & 0x8000u) {
				apu->psw |= SPC_N;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_N);
			}
			break;
		}
		case 0xbb:
			spc_inc(adr_dpx());
			break; /* inc dp+x       */
		case 0xbc: /* inc a          */
			spc_idle();
			apu->a++;
			spc_setzn(apu->a);
			break;
		case 0xbd: /* mov sp,x       */
			spc_idle();
			apu->sp = apu->x;
			break;
		case 0xbe: /* das            */
			spc_idle();
			spc_idle();
			if (apu->a > 0x99u || (apu->psw & SPC_C) == 0) {
				apu->a = (uint8_t)(apu->a - 0x60u);
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			if ((apu->a & 0x0Fu) > 9u || (apu->psw & SPC_H) == 0) {
				apu->a = (uint8_t)(apu->a - 6u);
			}
			spc_setzn(apu->a);
			break;
		case 0xbf: { /* mov a,(x)+     */
			uint16_t adr = adr_indp();

			apu->a = spc_read_slow(adr);
			spc_idle();
			spc_setzn(apu->a);
			break;
		}
		case 0xc0: /* di             */
			spc_idle();
			spc_idle();
			apu->psw = (uint8_t)(apu->psw & ~SPC_I);
			break;
		case 0xc4:
			break;
		case 0xc5:
			spc_movs(adr_abs());
			break; /* mov abs,a      */
		case 0xc6:
			spc_movs(adr_ind());
			break; /* mov (x),a      */
		case 0xc7:
			spc_movs(adr_idx());
			break; /* mov (dp+x),a   */
		case 0xc8:
			break;
		case 0xc9:
			spc_movsx(adr_abs());
			break; /* mov abs,x      */
		case 0xca: { /* mov1 abs.bit,c */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);
			uint8_t value = (uint8_t)((spc_read_slow(adr) & ~(1u << bit)) | (((apu->psw & SPC_C) ? 1u : 0u) << bit));

			spc_idle();
			spc_write_slow(adr, value);
			break;
		}
		case 0xcb:
			spc_movsy(adr_dp());
			break; /* mov dp,y       */
		case 0xcc:
			break;
		case 0xcd:
			break;
		case 0xce: /* pop x          */
			spc_idle();
			spc_idle();
			apu->x = spc_pop();
			break;
		case 0xcf: /* mul ya         */
			break;
		case 0xd0:
			break;
		case 0xd4:
			spc_movs(adr_dpx());
			break; /* mov dp+x,a     */
		case 0xd5:
			spc_movs(adr_abx());
			break; /* mov abs+x,a    */
		case 0xd6:
			spc_movs(adr_aby());
			break; /* mov abs+y,a    */
		case 0xd7:
			break;
		case 0xd8:
			spc_movsx(adr_dp());
			break; /* mov dp,x       */
		case 0xd9:
			spc_movsx(adr_dpy());
			break; /* mov dp+y,x     */
		case 0xda: { /* movw dp,ya     */
			break;
		}
		case 0xdb:
			spc_movsy(adr_dpx());
			break; /* mov dp+x,y     */
		case 0xdc: /* dec y          */
			spc_idle();
			apu->y--;
			spc_setzn(apu->y);
			break;
		case 0xdd: /* mov a,y        */
			break;
		case 0xde: { /* cbne dp+x,rel  */
			uint8_t value = spc_read_slow(adr_dpx());

			spc_idle();
			spc_branch(spc_read_slow(apu->pc), (uint8_t)(apu->a + (value ^ 0xFFu) + 1) != 0);
			break;
		}
		case 0xdf: /* daa            */
			spc_idle();
			spc_idle();
			if (apu->a > 0x99u || (apu->psw & SPC_C) != 0) {
				apu->a = (uint8_t)(apu->a + 0x60u);
				apu->psw |= SPC_C;
			}
			if ((apu->a & 0x0Fu) > 9u || (apu->psw & SPC_H) != 0) {
				apu->a = (uint8_t)(apu->a + 6u);
			}
			spc_setzn(apu->a);
			break;
		case 0xe0: /* clrv           */
			spc_idle();
			apu->psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H));
			break;
		case 0xe4: { /* mov a,dp */
			break;
		}
		case 0xe5:
			break;
		case 0xe6:
			break;
		case 0xe7:
			break;
		case 0xe8:
			break;
		case 0xe9:
			spc_movx(adr_abs());
			break; /* mov x,abs      */
		case 0xea: { /* not1 abs.bit   */
			uint16_t adr = 0;
			uint8_t bit = adr_bit(&adr);

			spc_write_slow(adr, (uint8_t)(spc_read_slow(adr) ^ (1u << bit)));
			break;
		}
		case 0xeb:
			break;
		case 0xec: { /* mov y,abs */
			break;
		}
		case 0xed: /* notc           */
			spc_idle();
			spc_idle();
			apu->psw ^= SPC_C;
			break;
		case 0xee: /* pop y          */
			spc_idle();
			spc_idle();
			apu->y = spc_pop();
			break;
		case 0xef: /* sleep (halt)   */
			spc_idle();
			spc_idle();
			apu->waiting = 1;
			break;
		case 0xf0:
			break;
		case 0xf4: { /* mov a,dp+x */
			break;
		}
		case 0xf5: { /* mov a,abs+x */
			break;
		}
		case 0xf6:
			break;
		case 0xf7:
			spc_mov(adr_idy());
			break; /* mov a,(dp)+y   */
		case 0xf8:
			spc_movx(adr_dp());
			break; /* mov x,dp       */
		case 0xf9:
			spc_movx(adr_dpy());
			break; /* mov x,dp+y     */
		case 0xfa: { /* mov dp,dp      */
			uint8_t src = 0;
			uint16_t dst = adr_dpdp(&src);

			spc_write_slow(dst, src);
			break;
		}
		case 0xfb:
			spc_movy(adr_dpx());
			break; /* mov y,dp+x     */
		case 0xfc: /* inc y          */
			break;
		case 0xfd: /* mov y,a        */
			break;
		case 0xfe: /* dbnz y,rel     */
			spc_idle();
			spc_idle();
			apu->y--;
			spc_branch(spc_read_slow(apu->pc), apu->y != 0);
			break;
		case 0xff: /* stop (halt)    */
			spc_idle();
			spc_idle();
			apu->stopped = 1;
			break;
		default:
			break;
	}
}

/* Executes one instruction (all of its bus cycles tick the APU). */

/* Hot opcode fast path: the SPC700 spends most cycles in branch, load/store
 * and simple idle opcodes.  Keeping them out of the 256-case switch gives
 * the interpreter a small hot instruction footprint on the EE. */
static void spc_exec_opcode(uint8_t opcode) {
	SnesApu* apu = &g_snes.apu;

	switch (opcode) {
		case 0xf0: /* beq */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_Z) != 0);
			return;
		case 0xd0: /* bne */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_Z) == 0);
			return;
		case 0x10: /* bpl */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_N) == 0);
			return;
		case 0x30: /* bmi */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_N) != 0);
			return;
		case 0x90: /* bcc */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_C) == 0);
			return;
		case 0xb0: /* bcs */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_C) != 0);
			return;
		case 0x50: /* bvc */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_V) == 0);
			return;
		case 0x70: /* bvs */
			spc_branch(spc_read(apu->pc), (apu->psw & SPC_V) != 0);
			return;
		case 0x2f: /* bra */
			spc_branch(spc_read(apu->pc), 1);
			return;
		case 0xec: { /* mov y,abs */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t ad = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));

			apu->y = spc_read(ad);
			spc_setzn(apu->y);
			return;
		}
		case 0xe4: { /* mov a,dp */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));

			apu->a = spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xf4: { /* mov a,dp+x */
			uint8_t offs = spc_read(apu->pc++);
			uint16_t ad;

			spc_idle();
			ad = (uint16_t)((uint8_t)(offs + apu->x) | ((apu->psw & SPC_P) ? 0x100u : 0u));
			apu->a = spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xf5: { /* mov a,abs+x */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t ad = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));

			spc_idle();
			ad = (uint16_t)(ad + apu->x);
			apu->a = spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xe5: { /* mov a,abs */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t ad = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));

			apu->a = spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xeb: { /* mov y,dp */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));

			apu->y = spc_read(ad);
			spc_setzn(apu->y);
			return;
		}
		case 0xfd: /* mov y,a */
			spc_idle();
			apu->y = apu->a;
			spc_setzn(apu->y);
			return;
		case 0xfc: /* inc y */
			spc_idle();
			apu->y++;
			spc_setzn(apu->y);
			return;
		case 0xdd: /* mov a,y */
			spc_idle();
			apu->a = apu->y;
			spc_setzn(apu->a);
			return;
		case 0x7d: /* mov a,x */
			spc_idle();
			apu->a = apu->x;
			spc_setzn(apu->a);
			return;
		case 0x3d: /* inc x */
			spc_idle();
			apu->x++;
			spc_setzn(apu->x);
			return;
		case 0x1d: /* dec x */
			spc_idle();
			apu->x--;
			spc_setzn(apu->x);
			return;
		case 0x1c: /* asl a */
			spc_idle();
			if (apu->a & 0x80u) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			apu->a = (uint8_t)(apu->a << 1);
			spc_setzn(apu->a);
			return;
		case 0x5c: /* lsr a */
			spc_idle();
			if (apu->a & 0x01u) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			apu->a >>= 1;
			spc_setzn(apu->a);
			return;
		case 0x7c: { /* ror a */
			int new_c = (apu->a & 0x01u) ? 1 : 0;

			spc_idle();
			apu->a = (uint8_t)((apu->a >> 1) | ((apu->psw & SPC_C) ? 0x80u : 0u));
			if (new_c) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			spc_setzn(apu->a);
			return;
		}
		case 0x3c: { /* rol a */
			int new_c = (apu->a & 0x80u) ? 1 : 0;

			spc_idle();
			apu->a = (uint8_t)((apu->a << 1) | ((apu->psw & SPC_C) ? 1u : 0u));
			if (new_c) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			spc_setzn(apu->a);
			return;
		}
		case 0x60: /* clrc */
			spc_idle();
			apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			return;
		case 0x80: /* setc */
			spc_idle();
			apu->psw |= SPC_C;
			return;
		case 0xda: { /* movw dp,ya */
			uint8_t off = spc_read(apu->pc++);
			uint16_t base = (uint16_t)(apu->psw & SPC_P ? 0x100u : 0x000u);
			uint16_t low = (uint16_t)(off | base);
			uint16_t high = (uint16_t)(((uint8_t)(off + 1u)) | base);

			spc_read(low);
			spc_write(low, apu->a);
			spc_write(high, apu->y);
			return;
		}
		case 0x4b: { /* lsr dp */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));
			uint8_t value = spc_read(ad);

			if (value & 0x01u) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			value >>= 1;
			spc_write(ad, value);
			spc_setzn(value);
			return;
		}
		case 0xcf: { /* mul ya */
			uint16_t result;

			apu->spc_budget -= 8;
			apu->spc_total += 8;
			result = (uint16_t)(apu->a * apu->y);
			apu->a = (uint8_t)result;
			apu->y = (uint8_t)(result >> 8);
			spc_setzn(apu->y);
			return;
		}
		case 0x3f: { /* call abs */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t dst = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));

			spc_idle();
			spc_write((uint16_t)(0x0100u | apu->sp), (uint8_t)(apu->pc >> 8));
			apu->sp--;
			spc_write((uint16_t)(0x0100u | apu->sp), (uint8_t)apu->pc);
			apu->sp--;
			apu->spc_budget -= 2;
			apu->spc_total += 2;
			apu->pc = dst;
			return;
		}
		case 0x6f: { /* ret */
			uint8_t low, high;

			apu->spc_budget -= 2;
			apu->spc_total += 2;
			apu->sp++;
			low = spc_read((uint16_t)(0x0100u | apu->sp));
			apu->sp++;
			high = spc_read((uint16_t)(0x0100u | apu->sp));
			apu->pc = (uint16_t)(low | ((uint16_t)high << 8));
			return;
		}
		case 0xc8: { /* cmp x,#imm */
			uint8_t value = spc_read(apu->pc++);
			int result = apu->x + (value ^ 0xFFu) + 1;

			if (result > 0xFF) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			spc_setzn((uint8_t)result);
			return;
		}
		case 0x68: { /* cmp a,#imm */
			uint8_t value = spc_read(apu->pc++);
			int result = apu->a + (value ^ 0xFFu) + 1;

			if (result > 0xFF) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			spc_setzn((uint8_t)result);
			return;
		}
		case 0xc4: { /* mov dp,a */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));

			spc_read(ad);
			spc_write(ad, apu->a);
			return;
		}
		case 0xcc: { /* mov abs,y */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t ad = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));

			spc_read(ad);
			spc_write(ad, apu->y);
			return;
		}
		case 0xe8: /* mov a,#imm */
			apu->a = spc_read(apu->pc++);
			spc_setzn(apu->a);
			return;
		case 0xcd: /* mov x,#imm */
			apu->x = spc_read(apu->pc++);
			spc_setzn(apu->x);
			return;
		case 0x8d: /* mov y,#imm */
			apu->y = spc_read(apu->pc++);
			spc_setzn(apu->y);
			return;
		case 0xf2: { /* clr1 dp */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));

			spc_write(ad, (uint8_t)(spc_read(ad) & ~(1u << (opcode >> 5))));
			return;
		}
		case 0xf6: { /* mov a,abs+y */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t ad = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));

			spc_idle();
			apu->a = spc_read((uint16_t)(ad + apu->y));
			spc_setzn(apu->a);
			return;
		}
		case 0xe7: { /* mov a,(dp+x) */
			uint8_t pointer = spc_read(apu->pc++);
			uint16_t base = (uint16_t)(apu->psw & SPC_P ? 0x100u : 0x000u);
			uint8_t lo = (uint8_t)(pointer + apu->x);
			uint16_t ad;

			spc_idle();
			ad = (uint16_t)(lo | base);
			ad = (uint16_t)(spc_read(ad) | ((uint16_t)spc_read((uint16_t)(((uint8_t)(lo + 1u)) | base)) << 8));
			apu->a = spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xe6: { /* mov a,(x) */
			uint16_t ad;

			spc_idle();
			ad = (uint16_t)(apu->x | ((apu->psw & SPC_P) ? 0x100u : 0x000u));
			apu->a = spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xd7: { /* mov (dp)+y,a */
			uint8_t pointer = spc_read(apu->pc++);
			uint16_t base = (uint16_t)(apu->psw & SPC_P ? 0x100u : 0x000u);
			uint16_t ptr, ad;

			ptr = (uint16_t)(spc_read((uint16_t)(pointer | base)) | ((uint16_t)spc_read((uint16_t)(((uint8_t)(pointer + 1u)) | base)) << 8));
			spc_idle();
			ad = (uint16_t)(ptr + apu->y);
			spc_read(ad);
			spc_write(ad, apu->a);
			return;
		}
		case 0x5e: { /* cmp y,abs */
			uint16_t lo = spc_read(apu->pc++);
			uint16_t ad = (uint16_t)(lo | ((uint16_t)spc_read(apu->pc++) << 8));
			uint8_t value = spc_read(ad);
			int result = apu->y + (value ^ 0xFFu) + 1;

			if (result > 0xFF) {
				apu->psw |= SPC_C;
			} else {
				apu->psw = (uint8_t)(apu->psw & ~SPC_C);
			}
			spc_setzn((uint8_t)result);
			return;
		}
		case 0xe3: { /* bbs dp,rel (bit 7) */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));
			uint8_t value = spc_read(ad);

			spc_idle();
			spc_branch(spc_read(apu->pc), (value & 0x80u) != 0);
			return;
		}
		case 0x2d: /* push a */
			spc_idle();
			spc_write((uint16_t)(0x0100u | apu->sp), apu->a);
			apu->sp--;
			spc_idle();
			return;
		case 0x24: { /* and a,dp */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));

			apu->a &= spc_read(ad);
			spc_setzn(apu->a);
			return;
		}
		case 0xde: { /* cbne dp+x,rel */
			uint8_t offs = spc_read(apu->pc++);
			uint16_t ad;
			uint8_t value;

			spc_idle();
			ad = (uint16_t)((uint8_t)(offs + apu->x) | ((apu->psw & SPC_P) ? 0x100u : 0u));
			value = spc_read(ad);
			spc_idle();
			spc_branch(spc_read(apu->pc), (uint8_t)(apu->a + (value ^ 0xFFu) + 1) != 0);
			return;
		}
		case 0x84: { /* adc a,dp */
			uint16_t ad = (uint16_t)(spc_read(apu->pc++) | ((apu->psw & SPC_P) ? 0x100u : 0u));
			uint8_t value = spc_read(ad);
			int c = (apu->psw & SPC_C) ? 1 : 0;
			int result = apu->a + value + c;
			uint8_t psw = (uint8_t)(apu->psw & ~(SPC_V | SPC_H | SPC_C));

			if (((apu->a ^ value) & 0x80u) == 0 && ((apu->a ^ result) & 0x80u) != 0) {
				psw |= SPC_V;
			}
			if (((apu->a & 0x0Fu) + (value & 0x0Fu) + c) > 0x0F) {
				psw |= SPC_H;
			}
			if (result > 0xFF) {
				psw |= SPC_C;
			}
			apu->psw = psw;
			apu->a = (uint8_t)result;
			spc_setzn(apu->a);
			return;
		}
		default:
			spc_exec_opcode_slow(opcode);
			return;
	}
}

static void spc_exec_one(void) {
	SnesApu* apu = &g_snes.apu;
	uint8_t opcode = spc_read(apu->pc++);

	spc_exec_opcode(opcode);
	if (apu->spc_budget < 0) {
		/* drop the accesses that ran past the sync budget */
		apu->spc_total += (uint32_t)apu->spc_budget;
		apu->spc_budget = 0;
	}
}

/* ---------------------------------------------------------------------- */
/* Public interface                                                        */
/* ---------------------------------------------------------------------- */

void spc_reset(void) {
	SnesApu* apu = &g_snes.apu;
	int n;

	apu->pc = 0xFFC0u; /* IPL ROM entry point */
	apu->sp = 0xEFu;
	apu->psw = 0x00u;
	apu->a = 0;
	apu->x = 0;
	apu->y = 0;
	apu->stopped = 0;
	apu->waiting = 0;

	apu->control = 0x80u; /* $F1: IPL ROM enabled, timers off */
	apu->ipl_enable = 1;
	apu->dsp_addr = 0;
	apu->aux_port = 0;
	for (n = 0; n < 3; n++) {
		apu->timer_div[n] = 0;
		apu->timer_cnt[n] = 0;
		apu->timer_pre[n] = 0;
	}
	for (n = 0; n < 4; n++) {
		apu->cpu_to_spc[n] = 0;
		apu->spc_to_cpu[n] = 0;
	}

	apu->apu_time = 0;
	apu->spc_acc = 0;
	apu->dsp_pending = 0;
	apu->spc_total = 0;
	apu->timer_pos = 0;
	apu->spc_budget = 0;
	apu->dsp_done_total = 0;
	/* dsp_reset() and ARAM contents are owned by snes.c */
}

/* Runs the S-DSP up to the given SPC cycle total.  DSP work is normally
 * deferred across apu_sync() calls so frequent CPU port polls do not switch
 * into the DSP for a couple of samples at a time; it is flushed before any
 * DSP register access and once at the end of the frame. */
static void apu_flush_dsp_to(uint32_t total) {
	SnesApu* apu = &g_snes.apu;
	int pending = (int)(total - apu->dsp_done_total);

	if (pending > 0) {
		apu->dsp_done_total = total;
		if (snes_prof_on) {
			uint32_t td0 = spc_prof_cycles();

			dsp_run(pending);
			snes_prof_dsp += spc_prof_cycles() - td0;
		} else {
			dsp_run(pending);
		}
	}
}

void apu_flush_dsp(void) {
	apu_flush_dsp_to(g_snes.apu.spc_total);
}

/* Minimum master-cycle delta before apu_sync() does work.  SNES audio
 * drivers poll $2140 in tight loops (every few dozen master cycles);
 * syncing on each poll costs a 64-bit subtract, a software divide and a
 * short SPC700 run, and the working set thrashes the 8 KB L1 D-cache.
 * Skipping deltas below this threshold lets the skipped time accumulate in
 * apu_time so the next qualifying sync processes it in one batch: the SPC
 * falls behind by at most ~256 master cycles (~12 SPC cycles, ~0.012 ms),
 * which is inaudible, while the per-frame sync count drops by ~90%. */
#define SNES_APU_SYNC_MIN_DELTA 256u

static void apu_sync_internal(int force) {
	SnesApu* apu = &g_snes.apu;
	uint64_t now = g_snes.master_time;
	uint64_t delta;

	if (now <= apu->apu_time) {
		return;
	}
	delta = now - apu->apu_time;
	/* Threshold path: only for opportunistic port-access syncs.  The forced
	 * (end-of-frame) sync always runs so no time is ever left unprocessed. */
	if (!force && delta < SNES_APU_SYNC_MIN_DELTA) {
		return;
	}
	apu->apu_time = now;
	if (delta > (UINT64_C(1) << 40)) {
		delta = UINT64_C(1) << 40; /* sanity clamp (200 s of master clock) */
	}
	apu->dsp_sync_start = apu->spc_total;
	/* spc_acc is in units of (master cycle * SNES_SPC_CLOCK); dividing by
	 * SNES_MASTER_CLOCK yields exact SPC cycles with no rounding drift.
	 * Fast path: deltas up to one chunk (4000 master cycles -> at most ~191
	 * SPC cycles) skip the loop entirely.  Larger deltas convert in
	 * 4000-master-cycle chunks so the math stays 32-bit. */
	{
		uint32_t rem = (uint32_t)apu->spc_acc;
		uint32_t cycles = 0;

		if (delta <= 4000u) {
			uint32_t num = rem + (uint32_t)delta * SNES_SPC_CLOCK;
			uint32_t q = num / SNES_MASTER_CLOCK;

			rem = num - q * SNES_MASTER_CLOCK;
			cycles = q;
		} else {
			while (delta != 0) {
				uint32_t chunk = (delta > 4000u) ? 4000u : (uint32_t)delta;
				uint32_t num = rem + chunk * SNES_SPC_CLOCK;
				uint32_t q = num / SNES_MASTER_CLOCK;

				rem = num - q * SNES_MASTER_CLOCK;
				cycles += q;
				delta -= chunk;
			}
		}
		apu->spc_acc = rem;
		apu->spc_budget += (int32_t)cycles;
	}
	while (apu->spc_budget > 0 && !apu->stopped && !apu->waiting) {
		spc_exec_one();
	}
	/* STOP/SLEEP (or a drained budget): keep DSP and timers running so
	 * audio continues to flow while the CPU is halted. */
	while (apu->spc_budget > 0) {
		apu->spc_budget--;
		apu->spc_total++;
	}
	/* A DSP write in this sync applies to the whole sync's pending sample
	 * batch (matching the per-sync DSP flush timing); otherwise leave the
	 * DSP work queued until a register access or end of frame. */
	if (apu->dsp_dirty) {
		apu->dsp_dirty = 0;
		apu_flush_dsp_to(apu->spc_total);
	}
}

void apu_sync(void) {
	apu_sync_internal(0);
}

void apu_sync_force(void) {
	apu_sync_internal(1);
}

static inline uint32_t spc_prof_cycles(void) {
#if defined(_EE)
	uint32_t v;

	__asm__ volatile("mfc0 %0, $9" : "=r"(v));
	return v;
#else
	return 0;
#endif
}

void apu_port_write(int port, uint8_t value) {
	if (snes_prof_on) {
		uint32_t t0 = spc_prof_cycles();

		apu_sync(); /* contract: always sync first */
		snes_prof_apu += spc_prof_cycles() - t0;
	} else {
		apu_sync(); /* contract: always sync first */
	}
	g_snes.apu.cpu_to_spc[port & 3] = value;
}

uint8_t apu_port_read(int port) {
	if (snes_prof_on) {
		uint32_t t0 = spc_prof_cycles();

		apu_sync(); /* contract: always sync first */
		snes_prof_apu += spc_prof_cycles() - t0;
	} else {
		apu_sync(); /* contract: always sync first */
	}
	return g_snes.apu.spc_to_cpu[port & 3];
}
