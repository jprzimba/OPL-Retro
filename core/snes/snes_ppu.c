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
static uint8_t s_scroll_latch;         /* first write of $210D-$2114      */
static uint8_t s_m7_latch;             /* first write of $211B-$2120      */
static uint8_t s_oam_lsb;              /* OAMDATA even-address byte       */
static uint8_t s_cg_lsb;               /* CGDATA first write              */
static uint8_t s_ct_flip;              /* bit0 OPHCT, bit1 OPVCT read #   */
static uint16_t s_m7_hofs, s_m7_vofs;  /* 13-bit mode 7 scroll           */

/* COLDATA fixed colour, 0..31 per channel */
static uint8_t s_fix_r, s_fix_g, s_fix_b;

/* running OAM byte address (10 bit, mirrors applied on access) */
static unsigned s_oam_addr;

/* brightness table: [level 0..15][channel 0..31] */
static uint8_t s_bright[16][32];
static int s_bright_ready;

/* per-line renderer state */
static uint16_t s_lay_color[5][256];   /* 0-3 = BG1-4, 4 = OBJ           */
static uint8_t s_lay_idx[5][256];      /* palette index, 0 = transparent  */
static uint8_t s_lay_prio[5][256];     /* priority level, 0 = none        */
static uint8_t s_lay_grp[5][256];      /* palette group (direct colour)   */
static uint8_t s_w1[256], s_w2[256];   /* window 1/2 inside flags         */
static uint8_t s_wc[256];              /* colour-math window test         */

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */
/* ---------------------------------------------------------------------- */

static void build_bright(void)
{
	int l, c;

	/* round(c * level / 15), identical to bsnes' lightTable */
	for (l = 0; l < 16; l++) {
		for (c = 0; c < 32; c++)
			s_bright[l][c] = (uint8_t)((c * l + 7) / 15);
	}
	s_bright_ready = 1;
}

/* VRAM is 64 KB = 0x8000 words; little-endian words. */
static uint16_t vram_word(unsigned w)
{
	unsigned b = (w & 0x7FFFu) << 1;

	return (uint16_t)(g_snes.ppu.vram[b] | (g_snes.ppu.vram[b + 1] << 8));
}

/* VMAIN bits 3-2: word address translation for bitmap formats. */
static unsigned vram_xlate(unsigned a)
{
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

static unsigned vmain_inc(void)
{
	static const uint8_t inc[4] = { 1, 32, 128, 128 };

	return inc[g_snes.ppu.vmain & 3];
}

/* OAM is 0x220 bytes; 0x220-0x3FF mirror 0x200-0x21F (fullsnes). */
static unsigned oam_index(unsigned b)
{
	b &= 0x3FFu;
	if (b >= 0x220u)
		b = 0x200u + (b & 0x1Fu);
	return b;
}

static uint8_t oam_read_byte(unsigned b)
{
	return g_snes.ppu.oam[oam_index(b)];
}

static void oam_write_byte(unsigned b, uint8_t v)
{
	g_snes.ppu.oam[oam_index(b)] = v;
}

/* Priority-rotation sprite: follows the running OAM address (bsnes
 * oamSetFirstObject / snes9x FirstSprite), 0 when rotation is disabled. */
static void oam_update_first(void)
{
	SnesPpu* p = &g_snes.ppu;

	p->obj_first = (p->oamadd & 0x8000u) ? (uint8_t)((s_oam_addr >> 2) & 0x7Fu) : 0;
}

/* 13-bit sign extension used by the mode 7 registers. */
static int int13(unsigned v)
{
	v &= 0x1FFFu;
	return (int)(v ^ 0x1000u) - 0x1000;
}

/* Mode 7 coefficient truncation quirk (bsnes Background::clip). */
static int m7_clip(int n)
{
	return (n & 0x2000) ? (n | ~1023) : (n & 1023);
}

/* Direct colour for 256-colour BGs (bsnes Screen::directColor). */
static uint16_t direct_colour(unsigned palette, unsigned grp)
{
	return (uint16_t)(((palette << 7) & 0x6000u) + ((grp << 10) & 0x1000u) +
			  ((palette << 4) & 0x0380u) + ((grp << 5) & 0x0040u) +
			  ((palette << 2) & 0x001Cu) + ((grp << 1) & 0x0002u));
}

/* Saturating colour-math blend (bsnes Screen::blend). */
static uint16_t blend_c(uint32_t x, uint32_t y, int subtract, int halve)
{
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
		if (halve)
			r = (r & 0x7BDEu) >> 1;
	}
	return (uint16_t)(r & 0x7FFFu);
}

/* Window logic (bsnes Window::test). one/two are the raw inside flags. */
static int win_test(int one_en, int one_inv, int two_en, int two_inv,
		    int mask, int one, int two)
{
	int a = one ^ one_inv;
	int b = two ^ two_inv;

	if (!one_en)
		return two_en ? b : 0;
	if (!two_en)
		return a;
	if (mask == 0)
		return a | b;
	if (mask == 1)
		return a & b;
	if (mask == 2)
		return a ^ b;
	return (a ^ b) ^ 1;          /* mask 3: XNOR */
}

/* CGWSEL clip masks: {never clip, clip inside, clip outside, always}. */
static const uint8_t s_cw[4][2] = { { 1, 1 }, { 0, 1 }, { 1, 0 }, { 0, 0 } };

/* ---------------------------------------------------------------------- */
/* Registers ($2100-$213F)                                                 */
/* ---------------------------------------------------------------------- */

void ppu_reset(void)
{
	SnesPpu* p = &g_snes.ppu;

	memset(p, 0, sizeof(SnesPpu));
	p->inidisp = 0x80;              /* forced blank at power-on */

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
	build_bright();
	/* g_snes.fb is intentionally left untouched */
}

void ppu_write(uint8_t reg, uint8_t value)
{
	SnesPpu* p = &g_snes.ppu;

	switch (reg) {
	case 0x00:                      /* INIDISP */
		p->inidisp = value;
		return;

	case 0x01:                      /* OBSEL */
		p->obsel = value;
		return;

	case 0x02:                      /* OAMADDL: reload low byte */
		p->oamadd = (uint16_t)((p->oamadd & 0xFF00u) | value);
		s_oam_addr = ((unsigned)(p->oamadd & 0x1FFu) << 1) & 0x3FFu;
		p->oam_flip = 0;
		oam_update_first();
		return;

	case 0x03:                      /* OAMADDH: reload bit8 + priority */
		p->oamadd = (uint16_t)((p->oamadd & 0x00FFu) | ((unsigned)value << 8));
		s_oam_addr = ((unsigned)(p->oamadd & 0x1FFu) << 1) & 0x3FFu;
		p->oam_flip = 0;
		oam_update_first();
		return;

	case 0x04: {                    /* OAMDATA: write-twice through OAM */
		unsigned b = s_oam_addr;

		if (b >= 0x200u) {
			oam_write_byte(b, value);
		} else if (!(b & 1u)) {
			s_oam_lsb = value;         /* even: memorize */
		} else {
			oam_write_byte(b - 1u, s_oam_lsb);
			oam_write_byte(b, value);
		}
		s_oam_addr = (b + 1u) & 0x3FFu;
		p->oam_flip = (uint8_t)(s_oam_addr & 1u);
		oam_update_first();
		return;
	}

	case 0x05:                      /* BGMODE */
		p->bgmode = value;
		p->bg3_priority = ((value & 7u) == 1u) ? (uint8_t)((value >> 3) & 1u) : 0;
		return;

	case 0x06:                      /* MOSAIC */
		p->mosaic = value;
		return;

	case 0x07: case 0x08: case 0x09: case 0x0A:      /* BGnSC */
		p->bg_sc[reg - 0x07] = value;
		return;

	case 0x0B: case 0x0C:                          /* BGnNBA */
		p->bg_nba[reg - 0x0B] = value;
		return;

	case 0x0D: case 0x0E: case 0x0F: case 0x10:
	case 0x11: case 0x12: case 0x13: case 0x14: {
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
			if (l == 0)
				s_m7_hofs = (uint16_t)(v & 0x1FFFu);   /* M7HOFS */
		} else {
			p->bg_vofs[l] = (uint16_t)(v & 0x03FFu);
			if (l == 0)
				s_m7_vofs = (uint16_t)(v & 0x1FFFu);   /* M7VOFS */
		}
		return;
	}

	case 0x15:                      /* VMAIN */
		p->vmain = value;
		return;

	case 0x16:                      /* VMADDL */
		p->vmadd = (uint16_t)((p->vmadd & 0xFF00u) | value);
		p->vmread = vram_word(vram_xlate(p->vmadd));
		return;

	case 0x17:                      /* VMADDH */
		p->vmadd = (uint16_t)((p->vmadd & 0x00FFu) | ((unsigned)value << 8));
		p->vmread = vram_word(vram_xlate(p->vmadd));
		return;

	case 0x18: {                    /* VMDATAL */
		unsigned a = vram_xlate(p->vmadd);

		p->vram[(a << 1) & 0xFFFFu] = value;
		if (!(p->vmain & 0x80u))
			p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
		return;
	}

	case 0x19: {                    /* VMDATAH */
		unsigned a = vram_xlate(p->vmadd);

		p->vram[((a << 1) | 1u) & 0xFFFFu] = value;
		if (p->vmain & 0x80u)
			p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
		return;
	}

	case 0x1A:                      /* M7SEL */
		p->m7sel = value;
		return;

	case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x20: {
		/* M7A-M7Y: shared two-write latch */
		uint16_t* regp;

		switch (reg) {
		case 0x1B: regp = &p->m7a; break;
		case 0x1C: regp = &p->m7b; break;
		case 0x1D: regp = &p->m7c; break;
		case 0x1E: regp = &p->m7d; break;
		case 0x1F: regp = &p->m7x; break;
		default:   regp = &p->m7y; break;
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

	case 0x21:                      /* CGADD */
		p->cgadd = value;
		p->cg_flip = 0;
		return;

	case 0x22:                      /* CGDATA: write-twice */
		if (!p->cg_flip) {
			s_cg_lsb = value;
			p->cg_flip = 1;
			return;
		}
		p->cg_flip = 0;
		p->cgram[p->cgadd] = (uint16_t)(((value & 0x7Fu) << 8) | s_cg_lsb);
		p->cgadd++;
		return;

	case 0x23:                      /* W12SEL */
		p->w12sel = value;
		return;

	case 0x24:                      /* W34SEL */
		p->w34sel = value;
		return;

	case 0x25:                      /* WOBJSEL */
		p->wobjsel = value;
		return;

	case 0x26:                      /* WH0 */
		p->wh0 = value;
		return;

	case 0x27:                      /* WH1 */
		p->wh1 = value;
		return;

	case 0x28:                      /* WH2 */
		p->wh2 = value;
		return;

	case 0x29:                      /* WH3 */
		p->wh3 = value;
		return;

	case 0x2A:                      /* WBGLOG */
		p->wbglog = value;
		return;

	case 0x2B:                      /* WOBJLOG */
		p->wobjlog = value;
		return;

	case 0x2C:                      /* TM */
		p->tm = value;
		return;

	case 0x2D:                      /* TS */
		p->ts = value;
		return;

	case 0x2E:                      /* TMW */
		p->tmw = value;
		return;

	case 0x2F:                      /* TSW */
		p->tsw = value;
		return;

	case 0x30:                      /* CGWSEL */
		p->cgwsel = value;
		return;

	case 0x31:                      /* CGADDSUB */
		p->cgadsub = value;
		return;

	case 0x32:                      /* COLDATA */
		if (value & 0x20u)
			s_fix_r = value & 0x1Fu;
		if (value & 0x40u)
			s_fix_g = value & 0x1Fu;
		if (value & 0x80u)
			s_fix_b = value & 0x1Fu;
		return;

	case 0x33:                      /* SETINI */
		p->setini = value;
		return;

	default:
		return;
	}
}

uint8_t ppu_read(uint8_t reg)
{
	SnesPpu* p = &g_snes.ppu;

	switch (reg) {
	case 0x34: case 0x35: case 0x36: {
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

	case 0x38:                      /* OAMDATAREAD */
		p->oam_read = oam_read_byte(s_oam_addr);
		s_oam_addr = (s_oam_addr + 1u) & 0x3FFu;
		p->oam_flip = (uint8_t)(s_oam_addr & 1u);
		oam_update_first();
		return p->oam_read;

	case 0x39: {                    /* VMDATALREAD: buffer + increment */
		uint8_t v = (uint8_t)p->vmread;

		if (!(p->vmain & 0x80u)) {
			p->vmread = vram_word(vram_xlate(p->vmadd));
			p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
		}
		return v;
	}

	case 0x3A: {                    /* VMDATAHREAD */
		uint8_t v = (uint8_t)(p->vmread >> 8);

		if (p->vmain & 0x80u) {
			p->vmread = vram_word(vram_xlate(p->vmadd));
			p->vmadd = (uint16_t)(p->vmadd + vmain_inc());
		}
		return v;
	}

	case 0x3B: {                    /* CGDATAREAD: read-twice */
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

	case 0x3C: {                    /* OPHCT: read-twice */
		uint8_t v;

		if (!(s_ct_flip & 1u))
			v = p->ppu1_latch;
		else
			v = (uint8_t)((p->ppu1_latch & 0xFEu) | p->h_latch_hi);
		s_ct_flip |= 1u;
		return v;
	}

	case 0x3D: {                    /* OPVCT: read-twice */
		uint8_t v;

		if (!(s_ct_flip & 2u))
			v = p->ppu2_latch;
		else
			v = (uint8_t)((p->ppu2_latch & 0xFEu) | p->v_latch_hi);
		s_ct_flip |= 2u;
		return v;
	}

	case 0x3E: {                    /* STAT77 */
		uint8_t v = (uint8_t)((p->stat77 & 0x3Fu) |
				      ((p->setini & 0x08u) ? 0x80u : 0u) |
				      ((p->setini & 0x01u) ? 0x40u : 0u));

		p->stat77 = v;
		return v;
	}

	case 0x3F: {                    /* STAT78 */
		uint8_t v = (uint8_t)((p->stat78 & 0x3Fu) |
				      ((p->setini & 0x08u) ? 0x80u : 0u) |
				      ((p->setini & 0x01u) ? 0x40u : 0u));

		p->stat78 = v;
		s_ct_flip = 0;          /* resets OPHCT/OPVCT read flip-flops */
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
	{ { 8, 11 }, { 7, 10 }, { 2, 5 }, { 1, 4 } },    /* mode 0 */
	{ { 6, 9 }, { 5, 8 }, { 1, 3 }, { 0, 0 } },      /* mode 1, BG3P = 0 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } },      /* mode 2 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } },      /* mode 3 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } },      /* mode 4 */
	{ { 3, 7 }, { 1, 5 }, { 0, 0 }, { 0, 0 } },      /* mode 5 */
	{ { 2, 5 }, { 0, 0 }, { 0, 0 }, { 0, 0 } },      /* mode 6 */
	{ { 2, 2 }, { 0, 0 }, { 0, 0 }, { 0, 0 } },      /* mode 7 (BG1) */
};

static const uint8_t s_bg_prio_m1b[4][2] = {
	{ 5, 8 }, { 4, 7 }, { 1, 10 }, { 0, 0 }
};

/* [mode][OAM priority 0-3] */
static const uint8_t s_obj_prio[8][4] = {
	{ 3, 6, 9, 12 }, { 2, 4, 7, 10 }, { 2, 4, 6, 8 }, { 2, 4, 6, 8 },
	{ 2, 4, 6, 8 }, { 2, 4, 6, 8 }, { 1, 3, 4, 6 }, { 1, 3, 4, 5 }
};

static const uint8_t s_obj_prio_m1b[4] = { 2, 3, 6, 9 };
static const uint8_t s_obj_prio_m7e[4] = { 2, 4, 6, 7 };

/* Bits per pixel per mode/layer; 0 = layer inactive in that mode. */
static const uint8_t s_bg_bpp[8][4] = {
	{ 2, 2, 2, 2 }, { 4, 4, 2, 0 }, { 4, 4, 0, 0 }, { 8, 4, 0, 0 },
	{ 8, 2, 0, 0 }, { 4, 2, 0, 0 }, { 4, 0, 0, 0 }, { 0, 0, 0, 0 }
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
/* Background layer renderer                                               */
/* ---------------------------------------------------------------------- */

static void render_bg(int l, int line, int mode, int bpp, int hires, int offset_mode,
		      const uint8_t* prio_tab)
{
	SnesPpu* p = &g_snes.ppu;
	uint16_t* color = s_lay_color[l];
	uint8_t* idx = s_lay_idx[l];
	uint8_t* prio_a = s_lay_prio[l];
	uint8_t* grp_a = s_lay_grp[l];
	int tile_size = (p->bgmode >> (4 + l)) & 1;
	int map_size = p->bg_sc[l] & 3;
	unsigned map_base = (unsigned)(p->bg_sc[l] >> 2) << 10;
	unsigned char_base = (unsigned)((l & 1) ? (p->bg_nba[l >> 1] >> 4)
						: (p->bg_nba[l >> 1] & 0x0F)) << 12;
	int hofs = p->bg_hofs[l];
	int vofs = p->bg_vofs[l];
	unsigned hsize = (unsigned)(hires ? 512 : 256) << tile_size << (map_size & 1);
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
	int mosaic = (p->mosaic >> l) & 1;
	int msize = ((p->mosaic >> 4) & 15) + 1;
	int hofs_eff = hires ? (hofs << 1) : hofs;
	int vline = line + 1;               /* SNES visible line = vcounter - 1 */
	int x;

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

	if (mosaic)
		vline = (line / msize) * msize + 1;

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
		int ly = vofs + vline;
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
				if (vth & 0x20)
					eh += off3_vscreen;
				if (vtv & 0x20)
					ev += off3_vscreen;
				off_he = vram_word(off3_base + eh);
				off_ve = (mode != 4) ? vram_word(off3_base + ev) : 0;
				off_last_key = key;
			}

			if (mode == 4) {
				/* one entry carries both H and V (bit15 selects) */
				if (off_he & (1u << (13 + l))) {
					if (off_he & 0x8000u)
						ly = vline + (int)off_he;
					else
						lx = px_h + (int)(off_he & ~7u) + (hofs_eff & 7);
				}
			} else {
				if (off_he & (1u << (13 + l)))
					lx = px_h + (int)(off_he & ~7u) + (hofs_eff & 7);
				if (off_ve & (1u << (13 + l)))
					ly = vline + (int)off_ve;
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

			if (htile & 0x20)
				ent += hscreen;
			if (vtile & 0x20)
				ent += vscreen;
			attr = vram_word(map_base + ent);
			c_char = attr & 0x03FFu;
			c_prio = prio_tab[(attr >> 13) & 1u];
			c_hflip = (int)((attr >> 14) & 1u);
			vflip = (int)((attr >> 15) & 1u);
			c_grp = (uint8_t)((attr >> 10) & 7u);

			/* sub-tile selection inside 16x16 cells / 16-hires blocks */
			if (htiles == 4 && ((((hoff & 8u) != 0u) ? 1 : 0) != c_hflip))
				c_char++;
			if (vtiles == 4 && ((((voff & 8u) != 0u) ? 1 : 0) != vflip))
				c_char += 16;

			row = (int)(voff & 7u);
			if (vflip)
				row ^= 7;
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

			if (bpp >= 4)
				cv |= (((c_p23 >> sh) & 1u) << 2) | (((c_p23 >> (sh + 8)) & 1u) << 3);
			if (bpp >= 8)
				cv |= (((c_p45 >> sh) & 1u) << 4) | (((c_p45 >> (sh + 8)) & 1u) << 5) |
				      (((c_p67 >> sh) & 1u) << 6) | (((c_p67 >> (sh + 8)) & 1u) << 7);
			if (!cv) {
				idx[x] = 0;
				continue;
			}
			/* 256-colour BGs ignore the palette group */
			ci = (unsigned)pal_base + (bpp == 8 ? 0u : ((unsigned)c_grp << grp_shift)) + cv;
			idx[x] = (uint8_t)ci;
			color[x] = p->cgram[ci & 0xFFu];
			prio_a[x] = c_prio;
			grp_a[x] = c_grp;
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Mode 7 (BG1, optional BG2 with EXTBG)                                   */
/* ---------------------------------------------------------------------- */

static void render_mode7(int line, int which, uint8_t prio_bg1)
{
	SnesPpu* p = &g_snes.ppu;
	uint16_t* color = s_lay_color[which];
	uint8_t* idx = s_lay_idx[which];
	uint8_t* prio_a = s_lay_prio[which];
	uint8_t* grp_a = s_lay_grp[which];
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
	if (p->mosaic & 1)
		vline = (line / msize) * msize + 1;
	if (vf)
		vline = 255 - vline;

	origin_x = ((a * m7_clip(hofs - hc)) & ~63) + ((b * m7_clip(vofs - vc)) & ~63) +
		   ((b * vline) & ~63) + (hc << 8);
	origin_y = ((c * m7_clip(hofs - hc)) & ~63) + ((d * m7_clip(vofs - vc)) & ~63) +
		   ((d * vline) & ~63) + (vc << 8);

	for (x = 0; x < 256; x++) {
		int px = (p->mosaic & 1) ? x - (x % msize) : x;
		int pixel_x, pixel_y, oob, tile, colour;
		unsigned map_w, pix_w;

		if (hf)
			px = 255 - px;
		/* arithmetic right shifts match the hardware/bsnes model */
		pixel_x = (origin_x + a * px) >> 8;
		pixel_y = (origin_y + c * px) >> 8;
		oob = ((pixel_x | pixel_y) & ~1023) != 0;

		/* map at even bytes: word = tile number in the low byte */
		map_w = ((((unsigned)pixel_y >> 3) & 0x7Fu) << 7) |
			(((unsigned)pixel_x >> 3) & 0x7Fu);
		tile = (repeat == 3 && oob) ? 0 : p->vram[(map_w << 1) & 0xFFFFu];

		/* tile data at odd bytes: pixel in the high byte */
		pix_w = (((unsigned)tile << 6) | (((unsigned)pixel_y & 7u) << 3) |
			 ((unsigned)pixel_x & 7u));
		colour = (repeat == 2 && oob) ? 0 : p->vram[((pix_w << 1) | 1u) & 0xFFFFu];

		if (which == 1) {
			/* BG2 (EXTBG): bit7 of the colour selects the priority */
			if (!(colour & 0x7F)) {
				idx[x] = 0;
				continue;
			}
			prio_a[x] = (colour & 0x80) ? 5 : 1;
			colour &= 0x7F;
		} else {
			if (!colour) {
				idx[x] = 0;
				continue;
			}
			prio_a[x] = prio_bg1;
		}
		idx[x] = (uint8_t)colour;
		color[x] = p->cgram[colour & 0xFFu];
		grp_a[x] = 0;
	}
}

/* ---------------------------------------------------------------------- */
/* OBJ renderer                                                            */
/* ---------------------------------------------------------------------- */

static void render_obj(int line, const uint8_t* prio_tab)
{
	SnesPpu* p = &g_snes.ppu;
	uint8_t* idx = s_lay_idx[4];
	int base_size = (p->obsel >> 5) & 7;
	int gap = (p->obsel >> 3) & 3;
	int tile_base = (p->obsel & 7) << 13;
	int items[32];
	int n_items = 0;
	int tiles = 0;
	int n, i;

	/* the "first opaque sprite wins" pass below must start from a clean
	 * line, otherwise pixels left by a previous render block updates */
	memset(idx, 0, 256);

	/* evaluation: priority order from the rotation sprite, max 32 */
	for (n = 0; n < 128 && n_items < 32; n++) {
		int s = (p->obj_first + n) & 127;
		unsigned o = (unsigned)s << 2;
		uint8_t hi = p->oam[0x200 + ((unsigned)s >> 2)];
		int large = (hi >> (((s & 3) << 1) + 1)) & 1;
		int w = s_obj_w[large][base_size];
		int h = s_obj_h[large][base_size];
		int x9 = p->oam[o] | ((((hi >> ((s & 3) << 1))) & 1) << 8);
		int d = (line - p->oam[o + 1]) & 0xFF;

		if (d >= h)
			continue;
		if (x9 > 256 && x9 + w - 1 < 512)
			continue;               /* fully off the right edge */
		items[n_items++] = s;
	}

	/* tile fetch + draw, highest priority first (first opaque wins) */
	for (i = 0; i < n_items && tiles < 34; i++) {
		int s = items[i];
		unsigned o = (unsigned)s << 2;
		uint8_t hi = p->oam[0x200 + ((unsigned)s >> 2)];
		int large = (hi >> (((s & 3) << 1) + 1)) & 1;
		int w = s_obj_w[large][base_size];
		int h = s_obj_h[large][base_size];
		int x9 = p->oam[o] | ((((hi >> ((s & 3) << 1))) & 1) << 8);
		int b2 = p->oam[o + 2];
		int b3 = p->oam[o + 3];
		int y = (line - p->oam[o + 1]) & 0xFF;
		int hflip = (b3 >> 6) & 1;
		int vflip = (b3 >> 7) & 1;
		int char9 = ((b3 & 1) << 8) | b2;
		int base = tile_base;
		int row_blk, tw, tx;
		int sx0 = x9 & 511;

		if (vflip) {
			if (w == h)
				y = h - 1 - y;
			else if (y < w)
				y = w - 1 - y;
			else
				y = w + (w - 1) - (y - w);
		}
		y &= 255;

		if (char9 & 0x100)
			base += (1 + gap) << 12;
		row_blk = ((((char9 >> 4) + (y >> 3)) & 15) << 4);
		tw = w >> 3;

		for (tx = 0; tx < tw && tiles < 34; tx++, tiles++) {
			int mx = hflip ? (tw - 1 - tx) : tx;
			unsigned taddr = (unsigned)(row_blk | (((char9 & 15) + mx) & 15));
			unsigned wa = (unsigned)(base + (taddr << 4) + (unsigned)(y & 7)) & 0x7FFFu;
			uint16_t p01 = vram_word(wa);
			uint16_t p23 = vram_word(wa + 8u);
			int sx = (sx0 + (tx << 3)) & 511;
			int dx = (sx >= 256) ? sx - 512 : sx;
			int c;

			for (c = 0; c < 8; c++) {
				int px = dx + c;
				int sh;
				unsigned cv, ci;

				if (px < 0 || px > 255)
					continue;
				if (idx[px])
					continue;
				sh = hflip ? c : 7 - c;
				cv = ((p01 >> sh) & 1u) | (((p01 >> (sh + 8)) & 1u) << 1) |
				     (((p23 >> sh) & 1u) << 2) | (((p23 >> (sh + 8)) & 1u) << 3);
				if (!cv)
					continue;
				ci = 128u + ((unsigned)((b3 >> 1) & 7) << 4) + cv;
				idx[px] = (uint8_t)ci;
				s_lay_color[4][px] = p->cgram[ci & 0xFFu];
				s_lay_prio[4][px] = prio_tab[(b3 >> 4) & 3];
				s_lay_grp[4][px] = 0;
			}
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Line compositor                                                         */
/* ---------------------------------------------------------------------- */

void ppu_render_line(int line)
{
	SnesPpu* p = &g_snes.ppu;
	uint16_t* dst;
	int mode, extbg, l, x;
	uint8_t ok, tm_ok, ts_ok, act;
	const uint8_t (*bp)[2];
	const uint8_t* op;
	int hires;

	if (line < 0 || line >= SNES_VISIBLE_H || g_snes.fb == NULL)
		return;
	if (!s_bright_ready)
		build_bright();

	dst = g_snes.fb + line * g_snes.fb_stride;

	/* forced blank: black; brightness 0 also yields black via the table */
	if (p->inidisp & 0x80u) {
		for (x = 0; x < 256; x++)
			dst[x] = 0x8000u;
		return;
	}

	mode = p->bgmode & 7;
	extbg = (p->setini >> 6) & 1;
	hires = (mode == 5 || mode == 6);
	ok = (uint8_t)(s_layer_ok[mode] | (mode == 7 && extbg ? 0x02u : 0u));
	act = (uint8_t)((p->tm | p->ts) & ok);

	bp = (mode == 1 && p->bg3_priority) ? s_bg_prio_m1b : s_bg_prio[mode];
	op = s_obj_prio[mode];
	if (mode == 1 && p->bg3_priority)
		op = s_obj_prio_m1b;
	else if (mode == 7 && extbg)
		op = s_obj_prio_m7e;

	/* ---- window ranges (edge-matched like bsnes Window::run) ---- */
	{
		int a1 = 0, st1 = 0, a2 = 0, st2 = 0;
		int c1en = (p->wobjsel >> 5) & 1, c1iv = (p->wobjsel >> 4) & 1;
		int c2en = (p->wobjsel >> 7) & 1, c2iv = (p->wobjsel >> 6) & 1;
		int cmask = (p->wobjlog >> 2) & 3;

		for (x = 0; x < 256; x++) {
			int one, two;

			if (x == p->wh0)
				a1 = 1;
			if (x == p->wh2)
				a2 = 1;
			one = a1 && !st1;
			two = a2 && !st2;
			if (x == p->wh1)
				st1 = 1;
			if (x == p->wh3)
				st2 = 1;
			s_w1[x] = (uint8_t)one;
			s_w2[x] = (uint8_t)two;
			if (c1en | c2en)
				s_wc[x] = (uint8_t)win_test(c1en, c1iv, c2en, c2iv, cmask, one, two);
			else
				s_wc[x] = 0;
		}
	}

	/* ---- render layers ---- */
	if (mode == 7) {
		if (act & 0x01u)
			render_mode7(line, 0, extbg ? 3 : 2);
		if (extbg && (act & 0x02u))
			render_mode7(line, 1, 0);
	} else {
		for (l = 0; l < 4; l++) {
			int bpp = s_bg_bpp[mode][l];

			if (!bpp || !((act >> l) & 1))
				continue;
			render_bg(l, line, mode, bpp, hires,
				  (mode == 2 || mode == 4 || mode == 6), bp[l]);
		}
	}
	if (act & 0x10u)
		render_obj(line, op);

	/* ---- composite main/sub screen + colour math ---- */
	tm_ok = (uint8_t)(p->tm & ok);
	ts_ok = (uint8_t)(p->ts & ok);
	{
		int level = p->inidisp & 15;
		int need_sub = ((p->cgwsel & 2u) != 0) && ((p->cgadsub & 0x3Fu) != 0);
		uint16_t fixed = (uint16_t)(((unsigned)s_fix_b << 10) | ((unsigned)s_fix_g << 5) |
					    s_fix_r);
		int subtract = (p->cgadsub >> 7) & 1;
		int direct_ok = ((p->cgwsel & 1u) != 0) && (mode == 3 || mode == 4 || mode == 7);
		uint8_t tmw = p->tmw, tsw = p->tsw;
		uint8_t cgwsel = p->cgwsel, cgadsub = p->cgadsub;
		uint8_t w_en1[5], w_iv1[5], w_en2[5], w_iv2[5], w_msk[5], w_cfg[5];

		/* per-layer window parameters */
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
			w_iv1[l] = (uint8_t)((sel >> sh) & 1);
			w_en1[l] = (uint8_t)((sel >> (sh + 1)) & 1);
			w_iv2[l] = (uint8_t)((sel >> (sh + 2)) & 1);
			w_en2[l] = (uint8_t)((sel >> (sh + 3)) & 1);
			w_msk[l] = (l < 4) ? (uint8_t)((p->wbglog >> (l << 1)) & 3)
					   : (uint8_t)(p->wobjlog & 3);
			w_cfg[l] = (uint8_t)((w_en1[l] | w_en2[l]) != 0);
		}

		for (x = 0; x < 256; x++) {
			int ml = -1, mp = 0, sp = 0;
			int m_idx = 0, m_grp = 0, sub_tr = 1;
			uint16_t mc = 0, sc = 0, out;
			int math_en, force_black, math_win, blend_en;

			/* main screen: highest priority layer in TM */
			for (l = 0; l < 5; l++) {
				uint8_t id;

				if (!((tm_ok >> l) & 1))
					continue;
				id = s_lay_idx[l][x];
				if (!id)
					continue;
				if (w_cfg[l] && ((tmw >> l) & 1) &&
				    win_test(w_en1[l], w_iv1[l], w_en2[l], w_iv2[l],
					     w_msk[l], s_w1[x], s_w2[x]))
					continue;
				if (s_lay_prio[l][x] > mp) {
					mp = s_lay_prio[l][x];
					ml = l;
					m_idx = id;
					m_grp = s_lay_grp[l][x];
				}
			}

			/* subscreen: highest priority layer in TS */
			if (need_sub) {
				for (l = 0; l < 5; l++) {
					if (!((ts_ok >> l) & 1))
						continue;
					if (!s_lay_idx[l][x])
						continue;
					if (w_cfg[l] && ((tsw >> l) & 1) &&
					    win_test(w_en1[l], w_iv1[l], w_en2[l], w_iv2[l],
						     w_msk[l], s_w1[x], s_w2[x]))
						continue;
					if (s_lay_prio[l][x] > sp) {
						sp = s_lay_prio[l][x];
						sc = s_lay_color[l][x];
					}
				}
				sub_tr = (sp == 0);
			}

			if (ml < 0) {
				mc = p->cgram[0];              /* backdrop */
				math_en = (cgadsub >> 5) & 1;
			} else {
				mc = s_lay_color[ml][x];
				math_en = (cgadsub >> ml) & 1;
				/* OBJ participates only through palettes 4-7 */
				if (ml == 4 && m_idx < 192)
					math_en = 0;
				if (direct_ok && ml == 0)
					mc = direct_colour(m_idx, m_grp);
			}

			force_black = !s_cw[(cgwsel >> 6) & 3][s_wc[x]];
			math_win = s_cw[(cgwsel >> 4) & 3][s_wc[x]];
			blend_en = math_en && math_win;

			if (!blend_en) {
				out = force_black ? 0u : mc;
			} else {
				int halve = ((cgadsub & 0x40u) != 0) && !force_black;
				int bmode = (cgwsel & 2u) != 0;
				uint32_t second;

				/* transparent subscreen falls back to the fixed
				 * colour without halving (fullsnes $2131 note) */
				if (bmode && sub_tr) {
					bmode = 0;
					halve = 0;
				}
				second = bmode ? sc : fixed;
				out = blend_c((uint32_t)(force_black ? 0u : mc), second,
					      subtract, halve);
			}

			dst[x] = (uint16_t)(0x8000u |
					    ((unsigned)s_bright[level][(out >> 10) & 31u] << 10) |
					    ((unsigned)s_bright[level][(out >> 5) & 31u] << 5) |
					    (unsigned)s_bright[level][out & 31u]);
		}
	}
}
