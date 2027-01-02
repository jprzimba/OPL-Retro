/*
 * snes_ppu.c - SNES PPU for the OPL SNES core.
 *
 * Implements the $2100-$213F register file (write latches, VRAM/OAM/CGRAM
 * access, read buffers) and the scanline renderer: background modes 0-7,
 * OBJ, windows, mosaic, colour math and brightness.
 *
 * Behaviour follows bsnes (bsnes/sfc/ppu sources) and fullsnes (Nocash),
 * cross-checked against snes9x where the two differ.
 *
 * Documented v1 approximations (see AGENTS.md):
 *   - Hires (modes 5/6 and SETINI.3 pseudo-hires) is output as 256 pixels:
 *     background layers sample every second hires pixel (full image
 *     content, half horizontal detail), OBJ stays in 256-pixel space and
 *     pseudo-hires itself is not composited.
 *   - Interlace and overscan are ignored (224 lines, non-interlaced).
 *   - VRAM/OAM/CGRAM writes are not blocked during active display.
 *   - Per the core contract STAT77/STAT78 expose bit7 = hires flag and
 *     bit6 = interlace flag from SETINI instead of the hardware
 *     range/time overflow flags (those are not tracked).
 *   - The 34-tile OBJ line budget is applied in priority order (the
 *     lowest-priority sprites of a line are dropped), matching fullsnes'
 *     "scan 32 entries, collect max 34 tiles" description.
 *   - The $210D/$2114 scroll latch and the $211B-$2120 mode 7 matrix
 *     latch are separate; hardware shares one latch between them (this
 *     only differs for interleaved single writes, which no game uses).
 *   - BG scroll is stored as the 10-bit completed value; mode 7 keeps a
 *     13-bit copy of the $210D/$210E result (s_m7_hofs/s_m7_vofs).
 */

#include "snes_machine.h"

#include <string.h>

/* ---------------------------------------------------------------------- */
/* File-scope state (not representable inside SnesPpu)                     */
/* ---------------------------------------------------------------------- */

/* write latches */
static uint8_t s_scroll_latch; /* first write of $210D-$2114      */
static uint8_t s_m7_latch; /* first write of $211B-$2120      */
static uint8_t s_oam_lsb; /* OAMDATA even-address byte       */
static uint8_t s_cg_lsb; /* CGDATA first write              */
static uint8_t s_ct_flip; /* bit0 OPHCT, bit1 OPVCT read #   */
static uint16_t s_m7_hofs, s_m7_vofs; /* 13-bit mode 7 scroll           */

/* COLDATA fixed colour, 0..31 per channel */
static uint8_t s_fix_r, s_fix_g, s_fix_b;

/* running OAM byte address (10 bit, mirrors applied on access) */
static unsigned s_oam_addr;

/* brightness table: [level 0..15][channel 0..31] */
static uint8_t s_bright[16][32];
static int s_bright_ready;

uint32_t snes_prof_ppu_bg;
uint32_t snes_prof_ppu_comp;
uint32_t snes_prof_ppu_obj;

static inline uint32_t ppu_prof_cycles(void) {
#if defined(_EE)
	uint32_t v;

	__asm__ volatile("mfc0 %0, $9" : "=r"(v));
	return v;
#else
	return 0;
#endif
}

/* ---------------------------------------------------------------------- */
/* PPU scratch memory                                                      */
/* ---------------------------------------------------------------------- */

/* On the PS2 EE the 16 KB scratchpad (0x70000000) holds the hot per-line
 * tables and token rows: it is on-chip SRAM outside the 8 KB data cache,
 * leaving the whole D-cache for VRAM, WRAM and ROM lines.  Everything in it
 * is rebuilt or refreshed at the start of every frame (ppu_frame_begin) and
 * the window cache is invalidated, so it is safe even if another component
 * touches the scratchpad between frames. */
#if defined(_EE)
	#define PPU_MEM_BASE ((uintptr_t)0x70000000u)
#else
static SNES_ALIGN16 uint8_t s_ppu_host_mem[0x2E00];
	#define PPU_MEM_BASE ((uintptr_t)s_ppu_host_mem)
#endif

/* Row layout: 16 tokens of left padding, 256+ screen tokens, right padding.
 * Screen pixel x lives at row[PPU_LAY_DATA + x]; the BG renderer writes its
 * tile chunks shifted by -r so the compositor always reads aligned rows. */
#define PPU_LAY_STRIDE 288
#define PPU_LAY_DATA 16

static uint16_t (*s_lay)[PPU_LAY_STRIDE]; /* 0x0000: per-layer tokens (0-3 = BG1-4, 4 = OBJ) */
static uint16_t (*s_mlay)[PPU_LAY_STRIDE]; /* 0x0B40: masked copy (one-screen windows)        */
static uint8_t* s_w1; /* 0x1680: window 1 inside flags                           */
static uint8_t* s_w2; /* 0x1780: window 2 inside flags                           */
static uint8_t* s_wc; /* 0x1880: colour-math window test                         */
static uint8_t s_wc_const; /* 1 = s_wc all zero, 2 = all one, 0 = mixed            */
static uint16_t* s_cgram_out; /* 0x1980: CGRAM values with 0x8000 set             */
static uint16_t* s_sub_blend; /* 0x1B80: subscreen + backdrop additive blend      */
static uint64_t* s_spread_msb; /* 0x1D80: bit-spread of a byte (pixel 0 = bit 7)   */
static uint64_t* s_spread_lsb; /* 0x2580: bit-spread of a byte (pixel 0 = bit 0)   */
static uint16_t* s_best; /* 0x2D80: 16-byte scratch for the MMI compositor         */

static uint32_t s_win_sig0 = 0xFFFFFFFFu, s_win_sig1 = 0xFFFFFFFFu, s_win_sig2 = 0xFFFFFFFFu;
static uint32_t s_cgram_gen = 1u;
static uint32_t s_sub_gen = 0u;
static uint32_t s_sub_cg0 = 0u;

/* ---------------------------------------------------------------------- */
/* Per-line PPU register snapshots for deferred line rendering             */
/*                                                                         */
/* During the visible part of a frame the PPU state is captured once per  */
/* line, but the expensive line renderers run together at VBlank.  This    */
/* keeps the CPU/SPC/DSP working set and the PPU working set from evicting */
/* each other out of the EE's tiny instruction/data caches on every line.  */
/* Mid-frame VRAM/OAM/CGRAM writes flush pending lines before the write and */
/* fall back to immediate rendering for the rest of the frame.             */
/* ---------------------------------------------------------------------- */

typedef struct
{
	uint16_t bg_hofs[4];
	uint16_t bg_vofs[4];
	uint16_t m7sel, m7a, m7b, m7c, m7d, m7x, m7y;
	uint16_t m7_hofs, m7_vofs;
	uint8_t inidisp, obsel, bgmode, mosaic;
	uint8_t bg_sc[4];
	uint8_t bg_nba[2];
	uint8_t tm, ts, tmw, tsw;
	uint8_t w12sel, w34sel, wobjsel;
	uint8_t wh0, wh1, wh2, wh3;
	uint8_t wbglog, wobjlog;
	uint8_t cgwsel, cgadsub, setini;
	uint8_t bg3_priority, obj_first;
	uint8_t fix_r, fix_g, fix_b;
} PpuLineSnap;

static PpuLineSnap s_defer_snap;
static int s_defer_pending;
static int s_defer_immediate;
static int s_defer_active;

static void ppu_snap_save(PpuLineSnap* s) {
	const SnesPpu* p = &g_snes.ppu;

	s->bg_hofs[0] = p->bg_hofs[0];
	s->bg_hofs[1] = p->bg_hofs[1];
	s->bg_hofs[2] = p->bg_hofs[2];
	s->bg_hofs[3] = p->bg_hofs[3];
	s->bg_vofs[0] = p->bg_vofs[0];
	s->bg_vofs[1] = p->bg_vofs[1];
	s->bg_vofs[2] = p->bg_vofs[2];
	s->bg_vofs[3] = p->bg_vofs[3];
	s->m7sel = p->m7sel;
	s->m7a = p->m7a;
	s->m7b = p->m7b;
	s->m7c = p->m7c;
	s->m7d = p->m7d;
	s->m7x = p->m7x;
	s->m7y = p->m7y;
	s->m7_hofs = s_m7_hofs;
	s->m7_vofs = s_m7_vofs;
	s->inidisp = p->inidisp;
	s->obsel = p->obsel;
	s->bgmode = p->bgmode;
	s->mosaic = p->mosaic;
	s->bg_sc[0] = p->bg_sc[0];
	s->bg_sc[1] = p->bg_sc[1];
	s->bg_sc[2] = p->bg_sc[2];
	s->bg_sc[3] = p->bg_sc[3];
	s->bg_nba[0] = p->bg_nba[0];
	s->bg_nba[1] = p->bg_nba[1];
	s->tm = p->tm;
	s->ts = p->ts;
	s->tmw = p->tmw;
	s->tsw = p->tsw;
	s->w12sel = p->w12sel;
	s->w34sel = p->w34sel;
	s->wobjsel = p->wobjsel;
	s->wh0 = p->wh0;
	s->wh1 = p->wh1;
	s->wh2 = p->wh2;
	s->wh3 = p->wh3;
	s->wbglog = p->wbglog;
	s->wobjlog = p->wobjlog;
	s->cgwsel = p->cgwsel;
	s->cgadsub = p->cgadsub;
	s->setini = p->setini;
	s->bg3_priority = p->bg3_priority;
	s->obj_first = p->obj_first;
	s->fix_r = s_fix_r;
	s->fix_g = s_fix_g;
	s->fix_b = s_fix_b;
}

static void ppu_snap_restore(const PpuLineSnap* s) {
	SnesPpu* p = &g_snes.ppu;

	p->bg_hofs[0] = s->bg_hofs[0];
	p->bg_hofs[1] = s->bg_hofs[1];
	p->bg_hofs[2] = s->bg_hofs[2];
	p->bg_hofs[3] = s->bg_hofs[3];
	p->bg_vofs[0] = s->bg_vofs[0];
	p->bg_vofs[1] = s->bg_vofs[1];
	p->bg_vofs[2] = s->bg_vofs[2];
	p->bg_vofs[3] = s->bg_vofs[3];
	p->m7sel = s->m7sel;
	p->m7a = s->m7a;
	p->m7b = s->m7b;
	p->m7c = s->m7c;
	p->m7d = s->m7d;
	p->m7x = s->m7x;
	p->m7y = s->m7y;
	s_m7_hofs = s->m7_hofs;
	s_m7_vofs = s->m7_vofs;
	p->inidisp = s->inidisp;
	p->obsel = s->obsel;
	p->bgmode = s->bgmode;
	p->mosaic = s->mosaic;
	p->bg_sc[0] = s->bg_sc[0];
	p->bg_sc[1] = s->bg_sc[1];
	p->bg_sc[2] = s->bg_sc[2];
	p->bg_sc[3] = s->bg_sc[3];
	p->bg_nba[0] = s->bg_nba[0];
	p->bg_nba[1] = s->bg_nba[1];
	p->tm = s->tm;
	p->ts = s->ts;
	p->tmw = s->tmw;
	p->tsw = s->tsw;
	p->w12sel = s->w12sel;
	p->w34sel = s->w34sel;
	p->wobjsel = s->wobjsel;
	p->wh0 = s->wh0;
	p->wh1 = s->wh1;
	p->wh2 = s->wh2;
	p->wh3 = s->wh3;
	p->wbglog = s->wbglog;
	p->wobjlog = s->wobjlog;
	p->cgwsel = s->cgwsel;
	p->cgadsub = s->cgadsub;
	p->setini = s->setini;
	p->bg3_priority = s->bg3_priority;
	p->obj_first = s->obj_first;
	s_fix_r = s->fix_r;
	s_fix_g = s->fix_g;
	s_fix_b = s->fix_b;
}

static void ppu_flush_deferred(void) {
	int i;

	if (s_defer_pending <= 0) {
		s_defer_pending = 0;
		return;
	}
	/* Every pending line shares the state captured when the batch started:
	 * ppu_write() flushes the batch before applying any register change. */
	ppu_snap_restore(&s_defer_snap);
	for (i = 0; i < s_defer_pending; i++) {
		ppu_render_line(i);
	}
	s_defer_pending = 0;
}

void ppu_defer_begin_frame(void) {
	s_defer_active = 1;
	s_defer_immediate = 0;
	s_defer_pending = 0;
}

void ppu_line_begin(int line) {
	if (line < 0 || line >= SNES_VISIBLE_H) {
		return;
	}
	if (s_defer_active && !s_defer_immediate) {
		if (s_defer_pending == 0) {
			ppu_snap_save(&s_defer_snap);
		}
		s_defer_pending = line + 1;
		return;
	}
	ppu_render_line(line);
}

void ppu_defer_vblank(void) {
	if (s_defer_active && !s_defer_immediate) {
		ppu_flush_deferred();
	}
}

static void ppu_memory_write_begin(void) {
	if (s_defer_active && !s_defer_immediate && s_defer_pending > 0 && g_snes.line >= 1 && g_snes.line <= SNES_VISIBLE_H) {
		ppu_flush_deferred();
		s_defer_immediate = 1;
	}
}

#if defined(_EE)
typedef struct
{
	uint32_t out, vram, map_row, char_base, hstart, wrap_mask, chunks, row2_norm;
	uint32_t prio0, prio1, pal_base, tab_msb, bpp;
} PpuBgParamsEe;

typedef struct
{
	uint32_t dst, m0, m1, m2, s0, cgbase, best;
} PpuCompParamsEe;

extern void ppu_clear_row_ee(uint16_t* row);
extern void ppu_build_sub_blend_ee(uint16_t* out, const uint16_t* cgram_out, uint32_t cg0);
extern void ppu_render_bg_ee(const PpuBgParamsEe* p);
extern void ppu_composite_fast_ee(const PpuCompParamsEe* p);
#endif

static void build_spread(void);

static void ppu_mem_init(void) {
	s_lay = (uint16_t(*)[PPU_LAY_STRIDE])(PPU_MEM_BASE + 0x0000u);
	s_mlay = (uint16_t(*)[PPU_LAY_STRIDE])(PPU_MEM_BASE + 0x0B40u);
	s_w1 = (uint8_t*)(PPU_MEM_BASE + 0x1680u);
	s_w2 = (uint8_t*)(PPU_MEM_BASE + 0x1780u);
	s_wc = (uint8_t*)(PPU_MEM_BASE + 0x1880u);
	s_cgram_out = (uint16_t*)(PPU_MEM_BASE + 0x1980u);
	s_sub_blend = (uint16_t*)(PPU_MEM_BASE + 0x1B80u);
	s_spread_msb = (uint64_t*)(PPU_MEM_BASE + 0x1D80u);
	s_spread_lsb = (uint64_t*)(PPU_MEM_BASE + 0x2580u);
	s_best = (uint16_t*)(PPU_MEM_BASE + 0x2D80u);
}

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */
/* ---------------------------------------------------------------------- */

static void build_bright(void) {
	int l, c;

	/* round(c * level / 15), identical to bsnes' lightTable */
	for (l = 0; l < 16; l++) {
		for (c = 0; c < 32; c++) {
			s_bright[l][c] = (uint8_t)((c * l + 7) / 15);
		}
	}
	s_bright_ready = 1;
}

/* VRAM is 64 KB = 0x8000 words; little-endian words.  The array is
 * 16-byte aligned (SNES_ALIGN16 in SnesPpu), so a 16-bit load is safe. */
static SNES_ALWAYSINLINE uint16_t vram_word(unsigned w) {
	return *(const uint16_t*)(const void*)(g_snes.ppu.vram + ((w & 0x7FFFu) << 1));
}

/* VMAIN bits 3-2: word address translation for bitmap formats. */
static unsigned vram_xlate(unsigned a) {
	switch ((g_snes.ppu.vmain >> 2) & 3) {
		case 1:
			return (a & 0xFF00u) | ((a << 3) & 0x00F8u) | ((a >> 5) & 7u);
		case 2:
			return (a & 0xFE00u) | ((a << 3) & 0x01F8u) | ((a >> 6) & 7u);
		case 3:
			return (a & 0xFC00u) | ((a << 3) & 0x03F8u) | ((a >> 7) & 7u);
		default:
			return a;
	}
}

static unsigned vmain_inc(void) {
	static const uint8_t inc[4] = { 1, 32, 128, 128 };

	return inc[g_snes.ppu.vmain & 3];
}

/* OAM is 0x220 bytes; 0x220-0x3FF mirror 0x200-0x21F (fullsnes). */
static unsigned oam_index(unsigned b) {
	b &= 0x3FFu;
	if (b >= 0x220u) {
		b = 0x200u + (b & 0x1Fu);
	}
	return b;
}

static uint8_t oam_read_byte(unsigned b) {
	return g_snes.ppu.oam[oam_index(b)];
}

static uint8_t s_obj_dirty = 1;

typedef struct
{
	uint16_t x9;
	uint8_t y;
	uint8_t w;
	uint8_t h;
	uint8_t b2;
	uint8_t b3;
} SnesObjCache;

#define OBJ_LIST_STRIDE 33 /* count byte + up to 32 sprite indices */
static SnesObjCache s_obj_cache[128];
static uint8_t s_obj_lines[SNES_VISIBLE_H * OBJ_LIST_STRIDE];
static uint8_t s_obj_first_cached;
static uint8_t s_obj_obsel_cached;

static void oam_write_byte(unsigned b, uint8_t v) {
	g_snes.ppu.oam[oam_index(b)] = v;
	s_obj_dirty = 1;
}

/* Priority-rotation sprite: follows the running OAM address (bsnes
 * oamSetFirstObject / snes9x FirstSprite), 0 when rotation is disabled. */
static void oam_update_first(void) {
	SnesPpu* p = &g_snes.ppu;

	p->obj_first = (p->oamadd & 0x8000u) ? (uint8_t)((s_oam_addr >> 2) & 0x7Fu) : 0;
}

/* 13-bit sign extension used by the mode 7 registers. */
static int int13(unsigned v) {
	v &= 0x1FFFu;
	return (int)(v ^ 0x1000u) - 0x1000;
}

/* Mode 7 coefficient truncation quirk (bsnes Background::clip). */
static int m7_clip(int n) {
	return (n & 0x2000) ? (n | ~1023) : (n & 1023);
}

/* Direct colour for 256-colour BGs (bsnes Screen::directColor). */
static SNES_ALWAYSINLINE uint16_t direct_colour(unsigned palette, unsigned grp) {
	return (uint16_t)(((palette << 7) & 0x6000u) + ((grp << 10) & 0x1000u) + ((palette << 4) & 0x0380u) + ((grp << 5) & 0x0040u) + ((palette << 2) & 0x001Cu) + ((grp << 1) & 0x0002u));
}

/* Saturating colour-math blend (bsnes Screen::blend). */
static SNES_ALWAYSINLINE uint16_t blend_c(uint32_t x, uint32_t y, int subtract, int halve) {
	uint32_t r;

	if (!subtract) {
		if (!halve) {
			uint32_t sum = x + y;
			uint32_t carry = (sum - ((x ^ y) & 0x0421u)) & 0x8420u;

			r = (sum - carry) | (carry - (carry >> 5));
		} else {
			r = (x + y - ((x ^ y) & 0x0421u)) >> 1;
		}
	} else {
		uint32_t diff = x - y + 0x8420u;
		uint32_t borrow = (diff - ((x ^ y) & 0x8420u)) & 0x8420u;

		r = (diff - borrow) & (borrow - (borrow >> 5));
		if (halve) {
			r = (r & 0x7BDEu) >> 1;
		}
	}
	return (uint16_t)(r & 0x7FFFu);
}

/* Builds the subscreen additive blend column: sub_blend[i] =
 * 0x8000 | sat_add(cg0, cgram_out[i] & 0x7fff).  Rebuilt lazily whenever a
 * CGRAM write happened; the line renderer overwrites entry 0 with the
 * per-line fixed colour output. */
static void build_sub_blend(uint32_t cg0) {
#if defined(_EE)
	ppu_build_sub_blend_ee(s_sub_blend, s_cgram_out, cg0);
#else
	int i;

	for (i = 0; i < 256; i++) {
		s_sub_blend[i] = (uint16_t)(0x8000u | blend_c(cg0, (uint32_t)(s_cgram_out[i] & 0x7FFFu), 0, 0));
	}
#endif
	s_sub_cg0 = cg0;
	s_sub_gen = s_cgram_gen;
}

/* CGWSEL clip masks: {never clip, clip inside, clip outside, always}. */
static const uint8_t s_cw[4][2] = { { 1, 1 }, { 0, 1 }, { 1, 0 }, { 0, 0 } };

/* ---------------------------------------------------------------------- */
/* Registers ($2100-$213F)                                                 */
/* ---------------------------------------------------------------------- */

void ppu_reset(void) {
	SnesPpu* p = &g_snes.ppu;

	ppu_mem_init();
	memset(p, 0, sizeof(SnesPpu));
	p->inidisp = 0x80; /* forced blank at power-on */

	s_scroll_latch = 0;
	s_m7_latch = 0;
	s_oam_lsb = 0;
	s_cg_lsb = 0;
	s_ct_flip = 0;
	s_m7_hofs = 0;
	s_m7_vofs = 0;
	s_fix_r = 0;
	s_fix_g = 0;
	s_fix_b = 0;
	s_oam_addr = 0;
	s_obj_dirty = 1;
	build_bright();
	build_spread();
	s_win_sig0 = s_win_sig1 = s_win_sig2 = 0xFFFFFFFFu;
	s_cgram_gen++;
	for (unsigned ci = 0; ci < 256; ci++) {
		s_cgram_out[ci] = 0x8000u;
	}
	/* g_snes.fb is intentionally left untouched */
}

/* Called once per frame from snes_run_frame.  The scratchpad tables are
 * rebuilt by ppu_reset() and kept in sync at their write sites (CGRAM,
 * VRAM/OAM/LBG registers), so there is no per-frame scratchpad refresh. */
void ppu_frame_begin(void) {
}

void ppu_write(uint8_t reg, uint8_t value) {
	SnesPpu* p = &g_snes.ppu;

	/* A mid-frame register write makes the already-pending lines use the
	 * old state (flushed here); later lines of this frame render immediately
	 * with the new register values. */
	ppu_memory_write_begin();

	switch (reg) {
		case 0x00: /* INIDISP */
			p->inidisp = value;
			return;

		case 0x01: /* OBSEL */
			p->obsel = value;
			return;

		case 0x02: /* OAMADDL: reload low byte */
			p->oamadd = (uint16_t)((p->oamadd & 0xFF00u) | value);
			s_oam_addr = ((unsigned)(p->oamadd & 0x1FFu) << 1) & 0x3FFu;
			p->oam_flip = 0;
			oam_update_first();
			return;

		case 0x03: /* OAMADDH: reload bit8 + priority */
			p->oamadd = (uint16_t)((p->oamadd & 0x00FFu) | ((unsigned)value << 8));
			s_oam_addr = ((unsigned)(p->oamadd & 0x1FFu) << 1) & 0x3FFu;
			p->oam_flip = 0;
			oam_update_first();
			return;

		case 0x04: { /* OAMDATA: write-twice through OAM */
			unsigned b = s_oam_addr;

			ppu_memory_write_begin();
			if (b >= 0x200u) {
				oam_write_byte(b, value);
			} else if (!(b & 1u)) {
				s_oam_lsb = value; /* even: memorize */
			} else {
				oam_write_byte(b - 1u, s_oam_lsb);
				oam_write_byte(b, value);
			}
			s_oam_addr = (b + 1u) & 0x3FFu;
			p->oam_flip = (uint8_t)(s_oam_addr & 1u);
			oam_update_first();
			return;
		}

		case 0x05: /* BGMODE */
			p->bgmode = value;
			p->bg3_priority = ((value & 7u) == 1u) ? (uint8_t)((value >> 3) & 1u) : 0;
			return;

		case 0x06: /* MOSAIC */
			p->mosaic = value;
			return;

		case 0x07:
		case 0x08:
		case 0x09:
		case 0x0A: /* BGnSC */
			p->bg_sc[reg - 0x07] = value;
			return;

		case 0x0B:
		case 0x0C: /* BGnNBA */
			p->bg_nba[reg - 0x0B] = value;
			return;

		case 0x0D:
		case 0x0E:
		case 0x0F:
		case 0x10:
		case 0x11:
		case 0x12:
		case 0x13:
		case 0x14: {
			/* BGnHOFS/$210D.. BGnVOFS/$2114: shared two-write latch.
			 * The second write completes the 10-bit scroll value. */
			int l = (reg - 0x0D) >> 1;
			int horiz = ((reg - 0x0D) & 1) == 0;
			uint16_t v;

			if (!p->scroll_flip) {
				s_scroll_latch = value;
				p->scroll_flip = 1;
				return;
			}
			p->scroll_flip = 0;
			v = (uint16_t)((value << 8) | s_scroll_latch);
			if (horiz) {
				p->bg_hofs[l] = (uint16_t)(v & 0x03FFu);
				if (l == 0) {
					s_m7_hofs = (uint16_t)(v & 0x1FFFu); /* M7HOFS */
				}
			} else {
				p->bg_vofs[l] = (uint16_t)(v & 0x03FFu);
				if (l == 0) {
					s_m7_vofs = (uint16_t)(v & 0x1FFFu); /* M7VOFS */
				}
			}
			return;
		}

		case 0x15: /* VMAIN */
			p->vmain = value;
			return;

		case 0x16: /* VMADDL */
			p->vmadd = (uint16_t)((p->vmadd & 0xFF00u) | value);
			p->vmread = vram_word(vram_xlate(p->vmadd));
			return;

		case 0x17: /* VMADDH */
			p->vmadd = (uint16_t)((p->vmadd & 0x00FFu) | ((unsigned)value << 8));
			p->vmread = vram_word(vram_xlate(p->vmadd));
			return;

		case 0x18: { /* VMDATAL */
			unsigned a = vram_xlate(p->vmadd);

			ppu_memory_write_begin();
			p->vram[(a << 1) & 0xFFFFu] = value;
			if (!(p->vmain & 0x80u)) {
				p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
			}
			return;
		}

		case 0x19: { /* VMDATAH */
			unsigned a = vram_xlate(p->vmadd);

			ppu_memory_write_begin();
			p->vram[((a << 1) | 1u) & 0xFFFFu] = value;
			if (p->vmain & 0x80u) {
				p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
			}
			return;
		}

		case 0x1A: /* M7SEL */
			p->m7sel = value;
			return;

		case 0x1B:
		case 0x1C:
		case 0x1D:
		case 0x1E:
		case 0x1F:
		case 0x20: {
			/* M7A-M7Y: shared two-write latch */
			uint16_t* regp;

			switch (reg) {
				case 0x1B:
					regp = &p->m7a;
					break;
				case 0x1C:
					regp = &p->m7b;
					break;
				case 0x1D:
					regp = &p->m7c;
					break;
				case 0x1E:
					regp = &p->m7d;
					break;
				case 0x1F:
					regp = &p->m7x;
					break;
				default:
					regp = &p->m7y;
					break;
			}
			if (!p->m7_flip) {
				s_m7_latch = value;
				p->m7_flip = 1;
				return;
			}
			p->m7_flip = 0;
			*regp = (uint16_t)((value << 8) | s_m7_latch);
			return;
		}

		case 0x21: /* CGADD */
			p->cgadd = value;
			p->cg_flip = 0;
			return;

		case 0x22: { /* CGDATA: write-twice */
			uint32_t old_gen = s_cgram_gen;
			unsigned idx;

			if (!p->cg_flip) {
				s_cg_lsb = value;
				p->cg_flip = 1;
				return;
			}
			p->cg_flip = 0;
			idx = p->cgadd;
			ppu_memory_write_begin();
			p->cgram[idx] = (uint16_t)(((value & 0x7Fu) << 8) | s_cg_lsb);
			s_cgram_out[idx] = (uint16_t)(p->cgram[idx] | 0x8000u);
			s_cgram_gen++;
			if (idx != 0u && s_sub_gen == old_gen && s_sub_cg0 == (uint32_t)(s_cgram_out[0] & 0x7FFFu)) {
				s_sub_blend[idx] = (uint16_t)(0x8000u | blend_c(s_sub_cg0, (uint32_t)(s_cgram_out[idx] & 0x7FFFu), 0, 0));
				s_sub_gen = s_cgram_gen;
			}
			p->cgadd++;
			return;
		}

		case 0x23: /* W12SEL */
			p->w12sel = value;
			return;

		case 0x24: /* W34SEL */
			p->w34sel = value;
			return;

		case 0x25: /* WOBJSEL */
			p->wobjsel = value;
			return;

		case 0x26: /* WH0 */
			p->wh0 = value;
			return;

		case 0x27: /* WH1 */
			p->wh1 = value;
			return;

		case 0x28: /* WH2 */
			p->wh2 = value;
			return;

		case 0x29: /* WH3 */
			p->wh3 = value;
			return;

		case 0x2A: /* WBGLOG */
			p->wbglog = value;
			return;

		case 0x2B: /* WOBJLOG */
			p->wobjlog = value;
			return;

		case 0x2C: /* TM */
			p->tm = value;
			return;

		case 0x2D: /* TS */
			p->ts = value;
			return;

		case 0x2E: /* TMW */
			p->tmw = value;
			return;

		case 0x2F: /* TSW */
			p->tsw = value;
			return;

		case 0x30: /* CGWSEL */
			p->cgwsel = value;
			return;

		case 0x31: /* CGADDSUB */
			p->cgadsub = value;
			return;

		case 0x32: /* COLDATA */
			if (value & 0x20u) {
				s_fix_r = value & 0x1Fu;
			}
			if (value & 0x40u) {
				s_fix_g = value & 0x1Fu;
			}
			if (value & 0x80u) {
				s_fix_b = value & 0x1Fu;
			}
			return;

		case 0x33: /* SETINI */
			p->setini = value;
			return;

		default:
			return;
	}
}

uint8_t ppu_read(uint8_t reg) {
	SnesPpu* p = &g_snes.ppu;

	switch (reg) {
		case 0x34:
		case 0x35:
		case 0x36: {
			/* MPYL/MPYM/MPYH: (int16)M7A * (int8)(M7B >> 8), 24 bit */
			int32_t prod = (int32_t)(int16_t)p->m7a * (int32_t)(int8_t)(p->m7b >> 8);

			return (uint8_t)((uint32_t)prod >> (8u * (reg - 0x34u)));
		}

		case 0x37: {
			/* SLHV: latch the H/V counters (light-gun interface) */
			unsigned h = g_snes.hdot & 0x1FFu;
			unsigned v = g_snes.line & 0x1FFu;

			p->ppu1_latch = (uint8_t)h;
			p->h_latch_hi = (uint8_t)((h >> 8) & 1u);
			p->ppu2_latch = (uint8_t)v;
			p->v_latch_hi = (uint8_t)((v >> 8) & 1u);
			return g_snes.open_bus;
		}

		case 0x38: /* OAMDATAREAD */
			p->oam_read = oam_read_byte(s_oam_addr);
			s_oam_addr = (s_oam_addr + 1u) & 0x3FFu;
			p->oam_flip = (uint8_t)(s_oam_addr & 1u);
			oam_update_first();
			return p->oam_read;

		case 0x39: { /* VMDATALREAD: buffer + increment */
			uint8_t v = (uint8_t)p->vmread;

			if (!(p->vmain & 0x80u)) {
				p->vmread = vram_word(vram_xlate(p->vmadd));
				p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
			}
			return v;
		}

		case 0x3A: { /* VMDATAHREAD */
			uint8_t v = (uint8_t)(p->vmread >> 8);

			if (p->vmain & 0x80u) {
				p->vmread = vram_word(vram_xlate(p->vmadd));
				p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
			}
			return v;
		}

		case 0x3B: { /* CGDATAREAD: read-twice */
			uint16_t c = p->cgram[p->cgadd];

			if (!p->cg_flip) {
				p->cg_read = (uint8_t)c;
				p->cg_flip = 1;
			} else {
				p->cg_read = (uint8_t)((p->cg_read & 0x80u) | ((c >> 8) & 0x7Fu));
				p->cg_flip = 0;
				p->cgadd++;
			}
			return p->cg_read;
		}

		case 0x3C: { /* OPHCT: read-twice */
			uint8_t v;

			if (!(s_ct_flip & 1u)) {
				v = p->ppu1_latch;
			} else {
				v = (uint8_t)((p->ppu1_latch & 0xFEu) | p->h_latch_hi);
			}
			s_ct_flip |= 1u;
			return v;
		}

		case 0x3D: { /* OPVCT: read-twice */
			uint8_t v;

			if (!(s_ct_flip & 2u)) {
				v = p->ppu2_latch;
			} else {
				v = (uint8_t)((p->ppu2_latch & 0xFEu) | p->v_latch_hi);
			}
			s_ct_flip |= 2u;
			return v;
		}

		case 0x3E: { /* STAT77 */
			uint8_t v = (uint8_t)((p->stat77 & 0x3Fu) | ((p->setini & 0x08u) ? 0x80u : 0u) | ((p->setini & 0x01u) ? 0x40u : 0u));

			p->stat77 = v;
			return v;
		}

		case 0x3F: { /* STAT78 */
			uint8_t v = (uint8_t)((p->stat78 & 0x3Fu) | ((p->setini & 0x08u) ? 0x80u : 0u) | ((p->setini & 0x01u) ? 0x40u : 0u));

			p->stat78 = v;
			s_ct_flip = 0; /* resets OPHCT/OPVCT read flip-flops */
			return v;
		}

		default:
			/* write-only ports read as open bus */
			return g_snes.open_bus;
	}
}

/* ---------------------------------------------------------------------- */
/* Priority tables (bsnes ppu/io.cpp updateVideoMode)                      */
/* ---------------------------------------------------------------------- */

/* [mode][layer 0-3 = BG1-4][tile priority bit]; higher value wins. */
static const uint8_t s_bg_prio[8][4][2] = {
	{ { 8, 11 }, { 7, 10 }, { 2, 5 }, { 1, 4 } }, /* mode 0 */
	{ { 6, 9 }, { 5, 8 }, { 1, 3 }, { 0, 0 } }, /* mode 1, BG3P = 0 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } }, /* mode 2 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } }, /* mode 3 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } }, /* mode 4 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } }, /* mode 5 */
	{ { 2, 5 }, { 0, 0 }, { 0, 0 }, { 0, 0 } }, /* mode 6 */
	{ { 2, 2 }, { 0, 0 }, { 0, 0 }, { 0, 0 } }, /* mode 7 (BG1) */
};

static const uint8_t s_bg_prio_m1b[4][2] = {
	{ 5, 8 }, { 4, 7 }, { 1, 10 }, { 0, 0 }
};

/* [mode][OAM priority 0-3] */
static const uint8_t s_obj_prio[8][4] = {
	{ 3, 6, 9, 12 }, { 2, 4, 7, 10 }, { 2, 4, 6, 8 }, { 2, 4, 6, 8 }, { 2, 4, 6, 8 }, { 2, 4, 6, 8 }, { 1, 3, 4, 6 }, { 1, 3, 4, 5 }
};

static const uint8_t s_obj_prio_m1b[4] = { 2, 3, 6, 9 };
static const uint8_t s_obj_prio_m7e[4] = { 2, 4, 6, 7 };

/* Bits per pixel per mode/layer; 0 = layer inactive in that mode. */
static const uint8_t s_bg_bpp[8][4] = {
	{ 2, 2, 2, 2 }, { 4, 4, 2, 0 }, { 4, 4, 0, 0 }, { 8, 4, 0, 0 }, { 8, 2, 0, 0 }, { 4, 2, 0, 0 }, { 4, 0, 0, 0 }, { 0, 0, 0, 0 }
};

/* Layers renderable per mode (bit0-3 = BG1-4, bit4 = OBJ). */
static const uint8_t s_layer_ok[8] = {
	0x1F, 0x17, 0x13, 0x13, 0x13, 0x13, 0x11, 0x11
};

/* OBJ size tables from OBSEL bits 7-5 (fullsnes / bsnes OAM::width/height) */
static const uint8_t s_obj_w[2][8] = {
	{ 8, 8, 8, 16, 16, 32, 16, 16 },
	{ 16, 32, 64, 32, 64, 64, 32, 32 }
};
static const uint8_t s_obj_h[2][8] = {
	{ 8, 8, 8, 16, 16, 32, 32, 32 },
	{ 16, 32, 64, 32, 64, 64, 64, 32 }
};

/* ---------------------------------------------------------------------- */
/* Nibble expansion tables used by the tile decoders                       */
/* ---------------------------------------------------------------------- */

/* s_spread_msb[b]: 8 bytes, byte j = bit (7 - j) of b (tile pixel order).
 * s_spread_lsb[b]: 8 bytes, byte j = bit j of b (horizontally flipped). */
static void build_spread(void) {
	int b, j;

	for (b = 0; b < 256; b++) {
		uint64_t msb = 0, lsb = 0;

		for (j = 0; j < 8; j++) {
			msb |= (uint64_t)((b >> (7 - j)) & 1) << (j * 8);
			lsb |= (uint64_t)((b >> j) & 1) << (j * 8);
		}
		s_spread_msb[b] = msb;
		s_spread_lsb[b] = lsb;
	}
}

/* Converts the 8 packed palette indices in cvb (one byte each) into 8
 * tokens: token = cv ? (tbase | cv) : 0.  On the EE this is the MMI kernel
 * in snes_mmi.S (PEXTLB -> PCGTH -> PCPYH -> POR/PAND -> SQ); elsewhere the
 * scalar equivalent keeps the host harness working. */
#if defined(_EE)
extern void ppu_emit_tokens8_ee(uint16_t* dst, const uint64_t* cvb, uint32_t tbase);
static SNES_FORCEINLINE void emit_tokens8(uint16_t* dst, uint64_t cvb, uint32_t tbase) {
	ppu_emit_tokens8_ee(dst, &cvb, tbase);
}
#else
static void emit_tokens8(uint16_t* dst, uint64_t cvb, uint32_t tbase) {
	int j;

	for (j = 0; j < 8; j++) {
		unsigned cv = (unsigned)(cvb & 0xFFu);

		cvb >>= 8;
		dst[j] = (uint16_t)(cv ? (tbase + cv) : 0);
	}
}
#endif

/* Zero lines used to pad the unrolled compositor's layer pointer lists. */
static const uint16_t s_zero_line[256];

/* ---------------------------------------------------------------------- */
/* Background layer renderer                                               */
/* ---------------------------------------------------------------------- */

static void render_bg_generic(int l, int line, int mode, int bpp, int hires, int offset_mode, const uint8_t* prio_tab) {
	SnesPpu* p = &g_snes.ppu;
	uint16_t* out = s_lay[l] + PPU_LAY_DATA;
	int tile_size = (p->bgmode >> (4 + l)) & 1;
	int map_size = p->bg_sc[l] & 3;
	unsigned map_base = (unsigned)(p->bg_sc[l] >> 2) << 10;
	unsigned char_base = (unsigned)((l & 1) ? (p->bg_nba[l >> 1] >> 4)
	                                        : (p->bg_nba[l >> 1] & 0x0F))
		<< 12;
	unsigned hofs = p->bg_hofs[l];
	unsigned vofs = p->bg_vofs[l];
	unsigned hsize = 256u << tile_size << (map_size & 1);
	unsigned vsize = 256u << tile_size << ((map_size >> 1) & 1);
	unsigned hmask = hsize - 1u;
	unsigned vmask = vsize - 1u;
	int htiles = hires ? 4 : 3 + tile_size;
	int vtiles = 3 + tile_size;
	unsigned hscreen = (map_size & 1) ? (32u << 5) : 0u;
	unsigned vscreen = ((map_size >> 1) & 1) ? (32u << (5 + (map_size & 1))) : 0u;
	int k = 3 + (bpp == 2 ? 0 : (bpp == 4 ? 1 : 2));
	int grp_shift = (bpp == 2) ? 2 : 4;
	int pal_base = (mode == 0) ? (l << 5) : 0;
	int msize = ((p->mosaic >> 4) & 15) + 1;
	int mosaic = ((p->mosaic >> l) & 1) && (msize > 1);
	int hofs_eff = hires ? (int)(hofs << 1) : (int)hofs;
	int vline = line + 1; /* SNES visible line = vcounter - 1 */
	int x;

	/* Generic path: hires, offset-per-tile or mosaic. */
	{
		/* per-tile cache: voff is constant per line unless offset-per-tile */
		unsigned last_ckey = 0xFFFFFFFFu, last_voff = 0xFFFFFFFFu;
		unsigned c_char = 0;
		int c_hflip = 0;
		uint8_t c_prio = 0, c_grp = 0;
		uint16_t c_p01 = 0, c_p23 = 0, c_p45 = 0, c_p67 = 0;

		/* BG3 offset-per-tile (modes 2/4/6) */
		int off3_hofs = 0, off3_vofs = 0;
		unsigned off3_base = 0, off3_hmask = 0, off3_vmask = 0;
		unsigned off3_hscreen = 0, off3_vscreen = 0;
		int off3_htiles = 3, off3_vtiles = 3;
		int off_last_key = -1;
		uint16_t off_he = 0, off_ve = 0;

		if (mosaic) {
			vline = (line / msize) * msize + 1;
		}

		if (offset_mode) {
			int m3 = p->bg_sc[2] & 3;

			off3_hofs = p->bg_hofs[2];
			off3_vofs = p->bg_vofs[2];
			off3_base = (unsigned)(p->bg_sc[2] >> 2) << 10;
			/* the BG3 offset fetch runs in 256-pixel space even in hires */
			off3_hmask = (256u << ((p->bgmode >> 6) & 1) << (m3 & 1)) - 1u;
			off3_vmask = (256u << ((p->bgmode >> 6) & 1) << ((m3 >> 1) & 1)) - 1u;
			off3_hscreen = (m3 & 1) ? (32u << 5) : 0u;
			off3_vscreen = ((m3 >> 1) & 1) ? (32u << (5 + (m3 & 1))) : 0u;
			off3_htiles = hires ? 3 : 3 + ((p->bgmode >> 6) & 1);
			off3_vtiles = 3 + ((p->bgmode >> 6) & 1);
		}

		for (x = 0; x < 256; x++) {
			int sx = mosaic ? x - (x % msize) : x;
			int px_h = hires ? (sx << 1) : sx;
			int lx = hofs_eff + px_h;
			int ly = (int)vofs + vline;
			unsigned hoff, voff, ckey;

			if (offset_mode) {
				int key = sx + (off3_hofs & ~7);

				if (key != off_last_key) {
					unsigned hh = (unsigned)key & off3_hmask;
					unsigned vh = (unsigned)off3_vofs & off3_vmask;
					unsigned vv = (unsigned)(8 + off3_vofs) & off3_vmask;
					int ht = (int)(hh >> off3_htiles);
					int vth = (int)(vh >> off3_vtiles);
					int vtv = (int)(vv >> off3_vtiles);
					unsigned eh = (unsigned)((ht & 31) | ((vth & 31) << 5));
					unsigned ev = (unsigned)((ht & 31) | ((vtv & 31) << 5));

					if (ht & 0x20) {
						eh += off3_hscreen;
						ev += off3_hscreen;
					}
					if (vth & 0x20) {
						eh += off3_vscreen;
					}
					if (vtv & 0x20) {
						ev += off3_vscreen;
					}
					off_he = vram_word(off3_base + eh);
					off_ve = (mode != 4) ? vram_word(off3_base + ev) : 0;
					off_last_key = key;
				}

				if (mode == 4) {
					/* one entry carries both H and V (bit15 selects) */
					if (off_he & (1u << (13 + l))) {
						if (off_he & 0x8000u) {
							ly = vline + (int)off_he;
						} else {
							lx = px_h + (int)(off_he & ~7u) + (hofs_eff & 7);
						}
					}
				} else {
					if (off_he & (1u << (13 + l))) {
						lx = px_h + (int)(off_he & ~7u) + (hofs_eff & 7);
					}
					if (off_ve & (1u << (13 + l))) {
						ly = vline + (int)off_ve;
					}
				}
			}

			hoff = (unsigned)lx & hmask;
			voff = (unsigned)ly & vmask;
			ckey = hoff >> 3;

			if (ckey != last_ckey || voff != last_voff) {
				int htile = (int)(hoff >> htiles);
				int vtile = (int)(voff >> vtiles);
				unsigned ent = (unsigned)((htile & 31) | ((vtile & 31) << 5));
				unsigned attr;
				int vflip, row;
				unsigned wa;

				if (htile & 0x20) {
					ent += hscreen;
				}
				if (vtile & 0x20) {
					ent += vscreen;
				}
				attr = vram_word(map_base + ent);
				c_char = attr & 0x03FFu;
				c_prio = prio_tab[(attr >> 13) & 1u];
				c_hflip = (int)((attr >> 14) & 1u);
				vflip = (int)((attr >> 15) & 1u);
				c_grp = (uint8_t)((attr >> 10) & 7u);

				/* sub-tile selection inside 16x16 cells / 16-hires blocks */
				if (htiles == 4 && ((((hoff & 8u) != 0u) ? 1 : 0) != c_hflip)) {
					c_char++;
				}
				if (vtiles == 4 && ((((voff & 8u) != 0u) ? 1 : 0) != vflip)) {
					c_char += 16;
				}

				row = (int)(voff & 7u);
				if (vflip) {
					row ^= 7;
				}
				wa = (char_base + (c_char << k) + (unsigned)row) & 0x7FFFu;
				c_p01 = vram_word(wa);
				c_p23 = (bpp >= 4) ? vram_word(wa + 8u) : 0u;
				c_p45 = (bpp >= 8) ? vram_word(wa + 16u) : 0u;
				c_p67 = (bpp >= 8) ? vram_word(wa + 24u) : 0u;
				last_ckey = ckey;
				last_voff = voff;
			}

			{
				int sh = c_hflip ? (int)(hoff & 7u) : 7 - (int)(hoff & 7u);
				unsigned cv = ((c_p01 >> sh) & 1u) | (((c_p01 >> (sh + 8)) & 1u) << 1);
				unsigned ci;

				if (bpp >= 4) {
					cv |= (((c_p23 >> sh) & 1u) << 2) | (((c_p23 >> (sh + 8)) & 1u) << 3);
				}
				if (bpp >= 8) {
					cv |= (((c_p45 >> sh) & 1u) << 4) | (((c_p45 >> (sh + 8)) & 1u) << 5) | (((c_p67 >> sh) & 1u) << 6) | (((c_p67 >> (sh + 8)) & 1u) << 7);
				}
				if (!cv) {
					out[x] = 0;
					continue;
				}
				/* 256-colour BGs ignore the palette group for the index */
				ci = (unsigned)pal_base + (bpp == 8 ? 0u : ((unsigned)c_grp << grp_shift)) + cv;
				out[x] = (uint16_t)((c_prio << 12) | (bpp == 8 ? (((unsigned)c_grp << 8) | 0x800u) : 0u) | (ci & 0xFFu));
			}
		}
	}
}

/* Fast path for plain 256-pixel, tile_size 0, no mosaic/hires/offset lines.
 * On the EE it only computes the parameters the assembly kernel needs and
 * calls it directly; host builds use the full reference path below. */
static void render_bg(int l, int line, int mode, int bpp, int hires, int offset_mode, const uint8_t* prio_tab) {
#if defined(_EE)
	SnesPpu* p = &g_snes.ppu;
	int tile_size = (p->bgmode >> (4 + l)) & 1;
	int msize = ((p->mosaic >> 4) & 15) + 1;
	int mosaic = ((p->mosaic >> l) & 1) && (msize > 1);

	if (!hires && !offset_mode && !mosaic && tile_size == 0) {
		PpuBgParamsEe pr;
		unsigned map_size = p->bg_sc[l] & 3u;
		unsigned map_base = (unsigned)(p->bg_sc[l] >> 2) << 10;
		unsigned char_base = (unsigned)((l & 1) ? (p->bg_nba[l >> 1] >> 4) : (p->bg_nba[l >> 1] & 0x0F)) << 12;
		unsigned hofs = p->bg_hofs[l];
		unsigned vofs = p->bg_vofs[l];
		unsigned vsize = 256u << ((map_size >> 1) & 1u);
		unsigned vmask = vsize - 1u;
		unsigned vscreen = ((map_size >> 1) & 1u) ? (32u << (5u + (map_size & 1u))) : 0u;
		unsigned vline = (unsigned)(line + 1);
		unsigned voff = (vofs + vline) & vmask;
		unsigned vrow = voff & 7u;
		unsigned vtile = voff >> 3;
		unsigned vt_hi = (vtile & 0x20u) ? vscreen : 0u;
		unsigned vt_low = (vtile & 31u) << 5;
		unsigned wrap_mask = (map_size & 1u) ? 63u : 31u;
		unsigned hr = hofs & 7u;
		uint16_t* out = s_lay[l] + PPU_LAY_DATA;

		pr.out = (uint32_t)(uintptr_t)(out - (int)hr);
		pr.vram = (uint32_t)(uintptr_t)p->vram;
		pr.map_row = (((unsigned)map_base + vt_low + vt_hi) << 1) & 0xFFFFu;
		pr.char_base = ((char_base << 1) & 0xFFFFu);
		pr.hstart = ((unsigned)(hofs >> 3)) & wrap_mask;
		pr.wrap_mask = wrap_mask;
		pr.chunks = (hr != 0u) ? 33u : 32u;
		pr.row2_norm = (uint32_t)(vrow << 1);
		pr.prio0 = (uint32_t)prio_tab[0] << 12;
		pr.prio1 = (uint32_t)prio_tab[1] << 12;
		pr.pal_base = (mode == 0) ? (uint32_t)(l << 5) : 0u;
		pr.tab_msb = (uint32_t)(uintptr_t)s_spread_msb;
		pr.bpp = (uint32_t)bpp;
		ppu_render_bg_ee(&pr);
		return;
	}
#endif
	render_bg_generic(l, line, mode, bpp, hires, offset_mode, prio_tab);
}

/* ---------------------------------------------------------------------- */
/* Mode 7 (BG1, optional BG2 with EXTBG)                                   */
/* ---------------------------------------------------------------------- */

static void render_mode7(int line, int which, uint8_t prio_bg1) {
	SnesPpu* p = &g_snes.ppu;
	uint16_t* out = s_lay[which] + PPU_LAY_DATA;
	int a = (int)(int16_t)p->m7a;
	int b = (int)(int16_t)p->m7b;
	int c = (int)(int16_t)p->m7c;
	int d = (int)(int16_t)p->m7d;
	int hc = int13(p->m7x);
	int vc = int13(p->m7y);
	int hofs = int13(s_m7_hofs);
	int vofs = int13(s_m7_vofs);
	int msize = ((p->mosaic >> 4) & 15) + 1;
	int repeat = (p->m7sel >> 6) & 3;
	int hf = p->m7sel & 1;
	int vf = (p->m7sel >> 1) & 1;
	int vline = line + 1;
	int origin_x, origin_y;
	int x;

	/* BG1's mosaic enable covers both mode 7 layers (bsnes) */
	if (p->mosaic & 1) {
		vline = (line / msize) * msize + 1;
	}
	if (vf) {
		vline = 255 - vline;
	}

	origin_x = ((a * m7_clip(hofs - hc)) & ~63) + ((b * m7_clip(vofs - vc)) & ~63) + ((b * vline) & ~63) + (hc << 8);
	origin_y = ((c * m7_clip(hofs - hc)) & ~63) + ((d * m7_clip(vofs - vc)) & ~63) + ((d * vline) & ~63) + (vc << 8);

	if (p->mosaic & 1) {
		/* Mosaic path: px is quantised to msize-pixel blocks, so the affine
		 * source coordinate is not a simple linear ramp; keep per-pixel math.
		 * Mosaic is rare, so this path is not perf-critical. */
		for (x = 0; x < 256; x++) {
			int px = x - (x % msize);
			int pixel_x, pixel_y, oob, tile, colour;
			unsigned map_w, pix_w;

			if (hf) {
				px = 255 - px;
			}
			/* arithmetic right shifts match the hardware/bsnes model */
			pixel_x = (origin_x + a * px) >> 8;
			pixel_y = (origin_y + c * px) >> 8;
			oob = ((pixel_x | pixel_y) & ~1023) != 0;

			/* map at even bytes: word = tile number in the low byte */
			map_w = ((((unsigned)pixel_y >> 3) & 0x7Fu) << 7) | (((unsigned)pixel_x >> 3) & 0x7Fu);
			tile = (repeat == 3 && oob) ? 0 : p->vram[(map_w << 1) & 0xFFFFu];

			/* tile data at odd bytes: pixel in the high byte */
			pix_w = (((unsigned)tile << 6) | (((unsigned)pixel_y & 7u) << 3) | ((unsigned)pixel_x & 7u));
			colour = (repeat == 2 && oob) ? 0 : p->vram[((pix_w << 1) | 1u) & 0xFFFFu];

			if (which == 1) {
				/* BG2 (EXTBG): bit7 of the colour selects the priority */
				if (!(colour & 0x7F)) {
					out[x] = 0;
					continue;
				}
				out[x] = (uint16_t)(((colour & 0x80) ? (5 << 12) : (1 << 12)) | (colour & 0x7Fu));
			} else {
				if (!colour) {
					out[x] = 0;
					continue;
				}
				out[x] = (uint16_t)((prio_bg1 << 12) | 0x800u | (unsigned)(colour & 0xFF));
			}
		}
		return;
	}

	/* Fast path (no mosaic): the affine source coordinate advances by a
	 * constant step per output pixel, so the per-pixel multiplies (a*px and
	 * c*px) collapse into an accumulator add.  Horizontal flip only reverses
	 * the step direction and shifts the start point by a*255/c*255.  This is
	 * the hottest loop in Mode 7 titles (SMW intro, F1, Super Scope, ...) and
	 * removing 2 multiplies + the hf/mosaic branches per pixel is a measurable
	 * win on the EE's in-order pipeline. */
	{
		int acc_x = hf ? (origin_x + a * 255) : origin_x;
		int acc_y = hf ? (origin_y + c * 255) : origin_y;
		const int step_x = hf ? -a : a;
		const int step_y = hf ? -c : c;
		const int rep2 = (repeat == 2);
		const int rep3 = (repeat == 3);

		for (x = 0; x < 256; x++) {
			int pixel_x = acc_x >> 8;
			int pixel_y = acc_y >> 8;
			int oob, tile, colour;
			unsigned map_w, pix_w;

			acc_x += step_x;
			acc_y += step_y;

			oob = ((pixel_x | pixel_y) & ~1023) != 0;

			/* map at even bytes: word = tile number in the low byte */
			map_w = ((((unsigned)pixel_y >> 3) & 0x7Fu) << 7) | (((unsigned)pixel_x >> 3) & 0x7Fu);
			tile = (rep3 && oob) ? 0 : p->vram[(map_w << 1) & 0xFFFFu];

			/* tile data at odd bytes: pixel in the high byte */
			pix_w = (((unsigned)tile << 6) | (((unsigned)pixel_y & 7u) << 3) | ((unsigned)pixel_x & 7u));
			colour = (rep2 && oob) ? 0 : p->vram[((pix_w << 1) | 1u) & 0xFFFFu];

			if (which == 1) {
				/* BG2 (EXTBG): bit7 of the colour selects the priority */
				if (!(colour & 0x7F)) {
					out[x] = 0;
					continue;
				}
				out[x] = (uint16_t)(((colour & 0x80) ? (5 << 12) : (1 << 12)) | (colour & 0x7Fu));
			} else {
				if (!colour) {
					out[x] = 0;
					continue;
				}
				out[x] = (uint16_t)((prio_bg1 << 12) | 0x800u | (unsigned)(colour & 0xFF));
			}
		}
	}
}

/* ---------------------------------------------------------------------- */
/* OBJ renderer                                                            */
/* ---------------------------------------------------------------------- */

/* Evaluates OAM once per frame into a per-scanline sprite list and a small
 * decoded sprite cache.  OAM usually only changes during vblank, so the
 * per-line renderer no longer has to scan all 128 sprites on every line. */
static void build_obj_lines(void) {
	SnesPpu* p = &g_snes.ppu;
	int base_size = (p->obsel >> 5) & 7;
	int n, d;

	memset(s_obj_lines, 0, sizeof(s_obj_lines));
	for (n = 0; n < 128; n++) {
		int s = (p->obj_first + n) & 127;
		unsigned o = (unsigned)s << 2;
		uint8_t hi = p->oam[0x200 + ((unsigned)s >> 2)];
		int large = (hi >> (((s & 3) << 1) + 1)) & 1;
		int w = s_obj_w[large][base_size];
		int h = s_obj_h[large][base_size];
		int x9 = p->oam[o] | ((((hi >> ((s & 3) << 1))) & 1) << 8);
		int y = p->oam[o + 1];
		SnesObjCache* c = &s_obj_cache[s];

		if (x9 > 256 && x9 + w - 1 < 512) {
			c->h = 0; /* fully off screen: never appended to a line */
			continue;
		}
		c->x9 = (uint16_t)x9;
		c->y = (uint8_t)y;
		c->w = (uint8_t)w;
		c->h = (uint8_t)h;
		c->b2 = p->oam[o + 2];
		c->b3 = p->oam[o + 3];
		for (d = 0; d < h; d++) {
			int line = (y + d) & 0xFF;
			uint8_t* row;
			unsigned cnt;

			if (line >= SNES_VISIBLE_H) {
				continue;
			}
			row = &s_obj_lines[line * OBJ_LIST_STRIDE];
			cnt = row[0];
			if (cnt < 32) {
				row[1 + cnt] = (uint8_t)s;
				row[0] = (uint8_t)(cnt + 1);
			}
		}
	}
	s_obj_dirty = 0;
	s_obj_first_cached = p->obj_first;
	s_obj_obsel_cached = p->obsel;
}

static void render_obj(int line, const uint8_t* prio_tab) {
	SnesPpu* p = &g_snes.ppu;
	uint16_t* out = s_lay[4] + PPU_LAY_DATA;
	int gap = (p->obsel >> 3) & 3;
	int tile_base = (p->obsel & 7) << 13;
	const uint8_t* row;
	int count, tiles = 0, i;

#if defined(_EE)
	ppu_clear_row_ee(out);
#else
	memset(out, 0, 256 * sizeof(uint16_t));
#endif

	if (s_obj_dirty || p->obj_first != s_obj_first_cached || p->obsel != s_obj_obsel_cached) {
		build_obj_lines();
	}
	if (line < 0 || line >= SNES_VISIBLE_H) {
		return;
	}
	row = &s_obj_lines[line * OBJ_LIST_STRIDE];
	count = row[0];

	for (i = 0; i < count && tiles < 34; i++) {
		int s = row[1 + i];
		const SnesObjCache* c = &s_obj_cache[s];
		int w = c->w;
		int h = c->h;
		int x9 = c->x9;
		int b2 = c->b2;
		int b3 = c->b3;
		int y = (line - c->y) & 0xFF;
		int hflip = (b3 >> 6) & 1;
		int vflip = (b3 >> 7) & 1;
		int char9 = ((b3 & 1) << 8) | b2;
		int base = tile_base;
		int row_blk, tw, tx;
		int sx0 = x9 & 511;
		uint16_t tbase = (uint16_t)(prio_tab[(b3 >> 4) & 3] << 12);
		unsigned pal = 128u + ((unsigned)((b3 >> 1) & 7) << 4);

		if (vflip) {
			if (w == h) {
				y = h - 1 - y;
			} else if (y < w) {
				y = w - 1 - y;
			} else {
				y = w + (w - 1) - (y - w);
			}
		}
		y &= 255;

		if (char9 & 0x100) {
			base += (1 + gap) << 12;
		}
		row_blk = ((((char9 >> 4) + (y >> 3)) & 15) << 4);
		tw = w >> 3;

		for (tx = 0; tx < tw && tiles < 34; tx++, tiles++) {
			int mx = hflip ? (tw - 1 - tx) : tx;
			int sx = (sx0 + (tx << 3)) & 511;
			int dx = (sx >= 256) ? sx - 512 : sx;
			unsigned taddr;
			unsigned wa;
			uint16_t p01, p23;
			int cc;
			const uint64_t* tab;
			uint64_t cvb;
			unsigned tbase_tok;

			if (dx <= -8 || dx >= 256) {
				continue;
			}
			taddr = (unsigned)(row_blk | (((char9 & 15) + mx) & 15));
			wa = (unsigned)(base + (taddr << 4) + (unsigned)(y & 7)) & 0x7FFFu;
			p01 = vram_word(wa);
			p23 = vram_word(wa + 8u);
			tab = hflip ? s_spread_lsb : s_spread_msb;
			cvb = tab[p01 & 255] | (tab[p01 >> 8] << 1) | (tab[p23 & 255] << 2) | (tab[p23 >> 8] << 3);
			tbase_tok = (unsigned)tbase | pal;
			if (cvb == 0) {
				continue;
			}
			if (dx >= 0 && dx + 7 < 256) {
				uint16_t* d2 = out + dx;

				for (cc = 0; cc < 8; cc++) {
					unsigned cv = (unsigned)(cvb & 0xFFu);

					cvb >>= 8;
					if (cv && !d2[cc]) {
						d2[cc] = (uint16_t)(tbase_tok + cv);
					}
				}
			} else {
				for (cc = 0; cc < 8; cc++) {
					int px = dx + cc;
					unsigned cv = (unsigned)(cvb & 0xFFu);

					cvb >>= 8;
					if (px >= 0 && px < 256 && cv && !out[px]) {
						out[px] = (uint16_t)(tbase_tok + cv);
					}
				}
			}
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Windows                                                                 */
/* ---------------------------------------------------------------------- */

static void build_windows(const SnesPpu* p) {
	int c1en = (p->wobjsel >> 5) & 1, c1iv = (p->wobjsel >> 4) & 1;
	int c2en = (p->wobjsel >> 7) & 1, c2iv = (p->wobjsel >> 6) & 1;
	int cmask = (p->wobjlog >> 2) & 3;
	int x;

	memset(s_w1, 0, 256);
	if (p->wh0 <= p->wh1) {
		memset(s_w1 + p->wh0, 1, (size_t)(p->wh1 - p->wh0 + 1));
	}
	memset(s_w2, 0, 256);
	if (p->wh2 <= p->wh3) {
		memset(s_w2 + p->wh2, 1, (size_t)(p->wh3 - p->wh2 + 1));
	}

	if (!(c1en | c2en)) {
		memset(s_wc, 0, 256);
	} else if (c1en && !c2en) {
		for (x = 0; x < 256; x++) {
			s_wc[x] = (uint8_t)(s_w1[x] ^ c1iv);
		}
	} else if (!c1en && c2en) {
		for (x = 0; x < 256; x++) {
			s_wc[x] = (uint8_t)(s_w2[x] ^ c2iv);
		}
	} else {
		for (x = 0; x < 256; x++) {
			int a = s_w1[x] ^ c1iv;
			int b = s_w2[x] ^ c2iv;
			int v;

			if (cmask == 0) {
				v = a | b;
			} else if (cmask == 1) {
				v = a & b;
			} else if (cmask == 2) {
				v = a ^ b;
			} else {
				v = (a ^ b) ^ 1;
			}
			s_wc[x] = (uint8_t)v;
		}
	}
	{
		uint8_t first = s_wc[0];
		int all = 1;

		for (x = 1; x < 256; x++) {
			if (s_wc[x] != first) {
				all = 0;
				break;
			}
		}
		s_wc_const = all ? (first ? 2u : 1u) : 0u;
	}
}

/* Zero a contiguous (possibly unaligned) run of 16-bit tokens with 64-bit
 * stores; avoids calling libc memset from the per-layer-line window mask. */
static SNES_ALWAYSINLINE void zero_tokens(uint16_t* p, int count) {
	uint16_t* end;

	if (count <= 0) {
		return;
	}
	end = p + count;
	if ((uintptr_t)p & 2u) {
		*p++ = 0;
	}
	if (((uintptr_t)p & 4u) && (p + 2 <= end)) {
		*(uint32_t*)(void*)p = 0;
		p += 2;
	}
	while (p + 4 <= end) {
		*(uint64_t*)(void*)p = 0;
		p += 4;
	}
	while (p < end) {
		*p++ = 0;
	}
}

/* Single-window mask (en1 ^ en2): hidden region is a contiguous range.
 * SNES windows exclude the inside area unless the invert bit is set. */
static void mask_tokens_single(uint16_t* out, int wh_a, int wh_b, int inv) {
	int lo, hi;

	if (wh_a > wh_b) {
		/* empty window: s_w[] is 0 everywhere, hidden = inv */
		if (inv) {
			zero_tokens(out, 256);
		}
		return;
	}
	lo = wh_a;
	hi = wh_b;
	if (!inv) {
		/* hidden inside [lo..hi] */
		zero_tokens(out + lo, hi - lo + 1);
	} else {
		/* hidden outside [lo..hi] */
		if (lo > 0) {
			zero_tokens(out, lo);
		}
		if (hi < 255) {
			zero_tokens(out + hi + 1, 255 - hi);
		}
	}
}

static void mask_tokens(uint16_t* out, uint8_t sel, uint8_t logic) {
	int en1 = (sel >> 1) & 1;
	int iv1 = sel & 1;
	int en2 = (sel >> 3) & 1;
	int iv2 = (sel >> 2) & 1;
	int x;

	if (!en1 && !en2) {
		return;
	}
	if (!en1 && en2) {
		mask_tokens_single(out, g_snes.ppu.wh2, g_snes.ppu.wh3, iv2);
		return;
	}
	if (en1 && !en2) {
		mask_tokens_single(out, g_snes.ppu.wh0, g_snes.ppu.wh1, iv1);
		return;
	}
	switch (logic & 3) {
		case 0:
			for (x = 0; x < 256; x++) {
				out[x] &= (uint16_t)(-(int)(!((s_w1[x] ^ iv1) | (s_w2[x] ^ iv2))));
			}
			break;
		case 1:
			for (x = 0; x < 256; x++) {
				out[x] &= (uint16_t)(-(int)(!((s_w1[x] ^ iv1) & (s_w2[x] ^ iv2))));
			}
			break;
		case 2:
			for (x = 0; x < 256; x++) {
				out[x] &= (uint16_t)(-(int)(!((s_w1[x] ^ iv1) ^ (s_w2[x] ^ iv2))));
			}
			break;
		default:
			for (x = 0; x < 256; x++) {
				out[x] &= (uint16_t)(-(int)(((s_w1[x] ^ iv1) ^ (s_w2[x] ^ iv2)) ^ 1));
			}
			break;
	}
}

/* ---------------------------------------------------------------------- */
/* Line compositor                                                         */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE uint16_t mix_bright(const uint8_t* bright, uint16_t c) {
	if (bright == NULL) {
		return c; /* level 15 */
	}
	return (uint16_t)(((uint16_t)bright[(c >> 10) & 31] << 10) | ((uint16_t)bright[(c >> 5) & 31] << 5) | bright[c & 31]);
}

void ppu_render_line(int line) {
	SnesPpu* p = &g_snes.ppu;
	uint16_t* dst;
	int mode, extbg, l, x;
	uint8_t ok, tm_ok, ts_ok, act;
	const uint8_t(*bp)[2];
	const uint8_t* op;
	int hires, level;
	const uint8_t* bright;
	uint8_t sel_all[5], logic_all[5];
	int mlayer[4];
	const uint16_t* mptr[4];
	const uint16_t* sptr[4];
	int mn = 0, sn = 0;

	if (line < 0 || line >= SNES_VISIBLE_H || g_snes.fb == NULL) {
		return;
	}
	if (!s_bright_ready) {
		build_bright();
	}

	dst = g_snes.fb + line * g_snes.fb_stride;
	level = p->inidisp & 15;
	if ((p->inidisp & 0x80u) || level == 0) {
		/* forced blank, or brightness 0 which makes every colour black */
		for (x = 0; x < 256; x++) {
			dst[x] = 0x8000u;
		}
		return;
	}
	bright = (level == 15) ? NULL : s_bright[level];

	mode = p->bgmode & 7;
	extbg = (p->setini >> 6) & 1;
	hires = (mode == 5 || mode == 6);
	ok = (uint8_t)(s_layer_ok[mode] | (mode == 7 && extbg ? 0x02u : 0u));
	act = (uint8_t)((p->tm | p->ts) & ok);

	bp = (mode == 1 && p->bg3_priority) ? s_bg_prio_m1b : s_bg_prio[mode];
	op = s_obj_prio[mode];
	if (mode == 1 && p->bg3_priority) {
		op = s_obj_prio_m1b;
	} else if (mode == 7 && extbg) {
		op = s_obj_prio_m7e;
	}

	/* Need the window flags before rendering: a layer's window can be baked
	 * into its tokens directly. */
	for (l = 0; l < 5; l++) {
		uint8_t sel;
		int sh;

		if (l < 4) {
			sel = (l < 2) ? p->w12sel : p->w34sel;
			sh = (l & 3) << 2;
		} else {
			sel = p->wobjsel;
			sh = 0;
		}
		sel_all[l] = (uint8_t)(sel >> sh);
		logic_all[l] = (l < 4) ? (uint8_t)((p->wbglog >> (l << 1)) & 3) : (uint8_t)(p->wobjlog & 3);
	}
	tm_ok = (uint8_t)(p->tm & ok);
	ts_ok = (uint8_t)(p->ts & ok);
	{
		uint32_t ws0 = (uint32_t)p->wh0 | ((uint32_t)p->wh1 << 8) | ((uint32_t)p->wh2 << 16) | ((uint32_t)p->wh3 << 24);
		uint32_t ws1 = (uint32_t)p->w12sel | ((uint32_t)p->w34sel << 8) | ((uint32_t)p->wobjsel << 16) | ((uint32_t)p->wbglog << 24);
		uint32_t ws2 = (uint32_t)p->wobjlog;

		if (ws0 != s_win_sig0 || ws1 != s_win_sig1 || ws2 != s_win_sig2) {
			s_win_sig0 = ws0;
			s_win_sig1 = ws1;
			s_win_sig2 = ws2;
			if (((p->tmw | p->tsw) & act) || (p->wobjsel & 0xF0)) {
				build_windows(p);
			} else {
				memset(s_wc, 0, 256);
				s_wc_const = 1;
			}
		}
	}

	/* ---- render layers into tokens ---- */
	if (act & 0x0Fu) {
		if (mode == 7) {
			if (act & 0x01u) {
				render_mode7(line, 0, extbg ? 3 : 2);
			}
			if (extbg && (act & 0x02u)) {
				render_mode7(line, 1, 0);
			}
		} else {
			for (l = 0; l < 4; l++) {
				int bpp = s_bg_bpp[mode][l];

				if (!bpp || !((act >> l) & 1)) {
					continue;
				}
				if (snes_prof_on) {
					uint32_t t0 = ppu_prof_cycles();

					render_bg(l, line, mode, bpp, hires, (mode == 2 || mode == 4 || mode == 6), bp[l]);
					snes_prof_ppu_bg += ppu_prof_cycles() - t0;
				} else {
					render_bg(l, line, mode, bpp, hires, (mode == 2 || mode == 4 || mode == 6), bp[l]);
				}
			}
		}
	}
	if (act & 0x10u) {
		if (snes_prof_on) {
			uint32_t t0 = ppu_prof_cycles();

			render_obj(line, op);
			snes_prof_ppu_obj += ppu_prof_cycles() - t0;
		} else {
			render_obj(line, op);
		}
	}

	/* ---- per-layer window masks + layer lists ---- */
	for (l = 0; l < 5; l++) {
		uint8_t bit = (uint8_t)(1u << l);
		int use_m, use_s, m_eff, s_eff;
		uint16_t* row = s_lay[l] + PPU_LAY_DATA;
		const uint16_t* mrow = row;
		const uint16_t* srow = row;

		if (!(act & bit)) {
			continue;
		}
		use_m = (tm_ok & bit) != 0;
		use_s = (ts_ok & bit) != 0;
		m_eff = use_m && (sel_all[l] & 0x0A) && ((p->tmw >> l) & 1);
		s_eff = use_s && (sel_all[l] & 0x0A) && ((p->tsw >> l) & 1);
		if (m_eff == s_eff) {
			if (m_eff) {
				mask_tokens(row, sel_all[l], logic_all[l]);
			}
		} else if (!use_s) {
			if (m_eff) {
				mask_tokens(row, sel_all[l], logic_all[l]);
			}
		} else if (!use_m) {
			if (s_eff) {
				mask_tokens(row, sel_all[l], logic_all[l]);
			}
		} else if (m_eff) {
			/* layer shown on both screens, windowed on main only (rare) */
			memcpy(s_mlay[l], row, 256 * sizeof(uint16_t));
			mask_tokens(s_mlay[l], sel_all[l], logic_all[l]);
			mrow = s_mlay[l];
		} else {
			/* layer shown on both screens, windowed on sub only (rare) */
			memcpy(s_mlay[l], row, 256 * sizeof(uint16_t));
			mask_tokens(s_mlay[l], sel_all[l], logic_all[l]);
			srow = s_mlay[l];
		}
		if (use_m) {
			mlayer[mn] = l;
			mptr[mn] = mrow;
			mn++;
		}
		if (use_s) {
			sptr[sn] = srow;
			sn++;
		}
	}
	(void)bp;

	/* ---- composite ---- */
	{
		uint32_t tcomp0 = snes_prof_on ? ppu_prof_cycles() : 0;
		uint8_t cgadsub = p->cgadsub;
		int need_sub = ((p->cgwsel & 2u) != 0) && ((cgadsub & 0x3Fu) != 0);
		int subtract = (cgadsub >> 7) & 1;
		int halfbit = (cgadsub & 0x40) != 0;
		uint16_t fixed = (uint16_t)(((unsigned)s_fix_b << 10) | ((unsigned)s_fix_g << 5) | s_fix_r);
		int bmode = (p->cgwsel & 2u) != 0;
		int direct_ok = ((p->cgwsel & 1u) != 0) && (mode == 3 || mode == 4 || mode == 7);
		const uint8_t* cw_force = s_cw[(p->cgwsel >> 6) & 3];
		const uint8_t* cw_math = s_cw[(p->cgwsel >> 4) & 3];
		int has_force = ((p->cgwsel >> 6) & 3) != 0;
		const uint16_t* m0 = (mn > 0) ? mptr[0] : s_zero_line;
		const uint16_t* m1 = (mn > 1) ? mptr[1] : s_zero_line;
		const uint16_t* m2 = (mn > 2) ? mptr[2] : s_zero_line;
		const uint16_t* m3 = (mn > 3) ? mptr[3] : s_zero_line;
		int l0 = (mn > 0) ? mlayer[0] : -1;
		int l1 = (mn > 1) ? mlayer[1] : -1;
		int l2 = (mn > 2) ? mlayer[2] : -1;
		int l3 = (mn > 3) ? mlayer[3] : -1;
		const uint16_t* s0 = (sn > 0) ? sptr[0] : s_zero_line;
		const uint16_t* s1 = (sn > 1) ? sptr[1] : s_zero_line;
		const uint16_t* s2 = (sn > 2) ? sptr[2] : s_zero_line;
		const uint16_t* s3 = (sn > 3) ? sptr[3] : s_zero_line;

		int fast_layers = !has_force && ((cgadsub & 0x1Fu) == 0);
		int backdrop_math = (cgadsub >> 5) & 1;
		uint16_t backdrop_plain = (bright == NULL) ? s_cgram_out[0] : (uint16_t)(0x8000u | mix_bright(bright, (uint16_t)(s_cgram_out[0] & 0x7FFFu)));

		if (bright == NULL && !has_force && ((cgadsub & 0x1Fu) == 0) && !direct_ok && ((cgadsub >> 5) & 1) && bmode && need_sub && !subtract && !halfbit && (s_wc_const != 0u) && cw_math[s_wc_const - 1u] && mn == 3 && sn == 1) {
			/* Common case (e.g. Super Mario World): three opaque-capable main
			 * layers, one subscreen layer, only the backdrop uses add-type
			 * colour math with brightness 15. */
			const uint16_t* cm0 = mptr[0];
			const uint16_t* cm1 = mptr[1];
			const uint16_t* cm2 = mptr[2];
			const uint16_t* cs0 = sptr[0];
			uint32_t cg0 = s_cgram_out[0] & 0x7FFFu;
			uint32_t fsum = cg0 + fixed;
			uint32_t fcarry = (fsum - ((cg0 ^ fixed) & 0x0421u)) & 0x8420u;
			uint16_t fixed_out = (uint16_t)(0x8000u | ((fsum - fcarry) | (fcarry - (fcarry >> 5))));

			if (s_sub_gen != s_cgram_gen) {
				build_sub_blend(cg0);
			}
			s_sub_blend[0] = fixed_out;
#if defined(_EE)
			{
				PpuCompParamsEe cp;

				cp.dst = (uint32_t)(uintptr_t)dst;
				cp.m0 = (uint32_t)(uintptr_t)cm0;
				cp.m1 = (uint32_t)(uintptr_t)cm1;
				cp.m2 = (uint32_t)(uintptr_t)cm2;
				cp.s0 = (uint32_t)(uintptr_t)cs0;
				cp.cgbase = (uint32_t)(uintptr_t)s_cgram_out;
				cp.best = (uint32_t)(uintptr_t)s_best;
				ppu_composite_fast_ee(&cp);
				(void)cm0;
			}
#else
			{
				uint16_t* d2 = dst;

				for (x = 0; x < 256; x++) {
					uint16_t b = cm0[x];
					uint16_t t = cm1[x];
					uint16_t sb;

					if (t > b) {
						b = t;
					}
					t = cm2[x];
					if (t > b) {
						b = t;
					}
					if (b) {
						d2[x] = s_cgram_out[b & 0xFFu];
						continue;
					}
					sb = cs0[x];
					if (sb) {
						uint32_t y = s_cgram_out[sb & 0xFFu] & 0x7FFFu;
						uint32_t sum = cg0 + y;
						uint32_t carry = (sum - ((cg0 ^ y) & 0x0421u)) & 0x8420u;

						d2[x] = (uint16_t)(0x8000u | ((sum - carry) | (carry - (carry >> 5))));
					} else {
						d2[x] = fixed_out;
					}
				}
			}
#endif
		} else {
			for (x = 0; x < 256; x++) {
				uint16_t best = m0[x];
				int bl = l0;
				uint16_t t, mc, out;
				int math_en;

				t = m1[x];
				if (t > best) {
					best = t;
					bl = l1;
				}
				t = m2[x];
				if (t > best) {
					best = t;
					bl = l2;
				}
				t = m3[x];
				if (t > best) {
					best = t;
					bl = l3;
				}

				if (best == 0) {
					if (fast_layers && !backdrop_math) {
						dst[x] = backdrop_plain;
						continue;
					}
					mc = (uint16_t)(s_cgram_out[0] & 0x7FFFu); /* backdrop */
					math_en = backdrop_math;
				} else {
					unsigned idx = best & 0xFFu;

					if (fast_layers && !(direct_ok && (best & 0x800u))) {
						/* no colour math can touch this pixel */
						if (bright == NULL) {
							dst[x] = s_cgram_out[idx];
						} else {
							dst[x] = (uint16_t)(0x8000u | mix_bright(bright, (uint16_t)(s_cgram_out[idx] & 0x7FFFu)));
						}
						continue;
					}
					if (direct_ok && (best & 0x800u)) {
						mc = direct_colour(idx, (best >> 8) & 7u);
					} else {
						mc = (uint16_t)(s_cgram_out[idx] & 0x7FFFu);
					}
					math_en = (cgadsub >> bl) & 1;
					/* OBJ participates only through palettes 4-7 */
					if (bl == 4 && idx < 192) {
						math_en = 0;
					}
				}

				{
					uint8_t wc = s_wc[x];
					int force_black = has_force ? !cw_force[wc] : 0;
					int math_win = cw_math[wc];

					if (!(math_en && math_win)) {
						out = (uint16_t)(mc & (uint16_t) - (int)(!force_black));
						if (!has_force) {
							/* nothing can change the pixel any more */
							if (bright == NULL) {
								dst[x] = (uint16_t)(0x8000u | out);
							} else {
								dst[x] = (uint16_t)(0x8000u | ((uint16_t)bright[(out >> 10) & 31] << 10) | ((uint16_t)bright[(out >> 5) & 31] << 5) | bright[out & 31]);
							}
							continue;
						}
					} else {
						int halve = halfbit && !force_black;
						int bm = bmode;
						uint32_t second;

						if (bm) {
							uint16_t sb;

							if (need_sub) {
								if (sn == 1) {
									sb = s0[x];
								} else {
									uint16_t ts2;

									sb = s0[x];
									ts2 = s1[x];
									if (ts2 > sb) {
										sb = ts2;
									}
									ts2 = s2[x];
									if (ts2 > sb) {
										sb = ts2;
									}
									ts2 = s3[x];
									if (ts2 > sb) {
										sb = ts2;
									}
								}
							} else {
								sb = 0;
							}
							if (sb) {
								second = (uint16_t)(s_cgram_out[sb & 0xFFu] & 0x7FFFu);
							} else {
								/* transparent subscreen: fixed colour, no halving */
								bm = 0;
								halve = 0;
								second = fixed;
							}
						} else {
							second = fixed;
						}
						out = blend_c((uint32_t)(force_black ? 0u : mc), second, subtract, halve);
					}
				}

				dst[x] = (uint16_t)(0x8000u | mix_bright(bright, out));
			}
		}
		if (snes_prof_on) {
			snes_prof_ppu_comp += ppu_prof_cycles() - tcomp0;
		}
	}
}
