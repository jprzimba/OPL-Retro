#include "cps1.h"

#include <string.h>

#if defined(__GNUC__)
	#define CPS1_FAST_INLINE static __attribute__((always_inline)) inline
	#define CPS1_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
	#define CPS1_FAST_INLINE static __forceinline
	#define CPS1_NOINLINE __declspec(noinline)
#else
	#define CPS1_FAST_INLINE static inline
	#define CPS1_NOINLINE
#endif

#define CPS1_OBJ_BASE_REG 0
#define CPS1_SCROLL1_BASE_REG 1
#define CPS1_SCROLL2_BASE_REG 2
#define CPS1_SCROLL3_BASE_REG 3
#define CPS1_OTHER_BASE_REG 4
#define CPS1_PALETTE_BASE_REG 5
#define CPS1_SCROLL1_X_REG 6
#define CPS1_SCROLL1_Y_REG 7
#define CPS1_SCROLL2_X_REG 8
#define CPS1_SCROLL2_Y_REG 9
#define CPS1_SCROLL3_X_REG 10
#define CPS1_SCROLL3_Y_REG 11
#define CPS1_STARS1_X_REG 12
#define CPS1_STARS1_Y_REG 13
#define CPS1_STARS2_X_REG 14
#define CPS1_STARS2_Y_REG 15
#define CPS1_VIDEOCONTROL_REG 17

/* Visible 384x224 crop position within the CPS1 512x262 raw screen. */
#define CPS1_RAW_X_OFFSET 64
#define CPS1_RAW_Y_OFFSET 16

#define CPS1_TILE_DESC_MAX 64

static uint8_t cps1_fg_prio[CPS1_SCREEN_WIDTH];
static uint32_t cps1_spread4[256];
static uint8_t cps1_pair_mask[256];
static uint16_t cps1_pal_component[256];
static int cps1_spread4_ready;
/* Expanded two-pixel palette tables (one 256-entry uint32 table per 16-color
 * palette). Built lazily after palette updates and reused for all tile blits. */
static uint32_t cps1_pair_table[128][256];
static uint32_t cps1_pair_version[128];
static uint32_t cps1_palette_version = 1;
static uint16_t cps1_raw_palette[CPS1_PALETTE_ENTRIES];
static uint8_t cps1_raw_palette_pages;
static uint8_t cps1_pri_table[4][16];
/* Per-tile blank (all pen 15) cache: 2 bits per tile code (0 unknown, 1 blank, 2 opaque data). */
static uint8_t cps1_blank_cache_l1[0x20000 / 4];
static uint8_t cps1_blank_cache_l2[0x0c000 / 4];
static uint8_t cps1_blank_cache_l3[0x03000 / 4];

typedef struct
{
	const uint16_t* palette;
	const uint32_t* pair_tbl;
	uint32_t gfx_offset;
	int16_t sx;
	int16_t px0;
	int16_t px1;
	const uint8_t* pri_tbl;
	uint8_t hflip;
	uint8_t vflip;
	uint8_t valid;
	uint8_t opaque;
	uint8_t pairs;
	uint8_t fast;
} cps1_tile_desc_t;

static uint32_t cps1_base_word(int reg, uint32_t boundary) {
	uint32_t base = (uint32_t)g_cps1.cps_a_regs[reg] * 256u;

	base &= ~(boundary - 1u);
	base &= 0x3FFFFu;
	return base >> 1;
}

static uint16_t cps1_palette_rgb555(uint16_t palette) {
	int bright_index = (palette >> 12) & 0x0Fu;

	return (uint16_t)(0x8000u | cps1_pal_component[(bright_index << 4) | ((palette >> 8) & 0x0Fu)] | (cps1_pal_component[(bright_index << 4) | ((palette >> 4) & 0x0Fu)] << 5) | (cps1_pal_component[(bright_index << 4) | (palette & 0x0Fu)] << 10));
}

static void cps1_build_pair_table(int index) {
	uint32_t* table = cps1_pair_table[index];
	const uint16_t* palette = &g_cps1.palette_rgb[(uint32_t)index << 4];

	for (uint32_t b = 0; b < 256; b++) {
		table[b] = (uint32_t)palette[b & 15u] | ((uint32_t)palette[b >> 4] << 16);
	}
	cps1_pair_version[index] = cps1_palette_version;
}

static void cps1_init_spread_table(void) {
	int b;

	if (cps1_spread4_ready) {
		return;
	}
	for (b = 0; b < 256; b++) {
		uint32_t value = 0;

		for (int x = 0; x < 8; x++) {
			if ((b & (0x80 >> x)) != 0) {
				value |= 1u << (4 * x);
			}
		}
		cps1_spread4[b] = value;
		cps1_pair_mask[b] = (uint8_t)((((b & 15u) != 15u) ? 1u : 0u) | (((b >> 4) != 15u) ? 2u : 0u));
	}
	for (int bright_index = 0; bright_index < 16; bright_index++) {
		int bright = 0x0F + (bright_index << 1);

		for (int c = 0; c < 16; c++) {
			int v = ((c * 0x11 * bright) / 0x2D) >> 3;

			cps1_pal_component[(bright_index << 4) | c] = (uint16_t)v;
		}
	}
	cps1_spread4_ready = 1;
}

void cps1_video_decode_gfx_rom(void) {
	uint32_t* words;
	uint32_t count;

	if ((g_cps1.gfx_rom == NULL) || (g_cps1.gfx_rom_size < CPS1_GFX_SIZE)) {
		return;
	}
	cps1_init_spread_table();
	words = (uint32_t*)g_cps1.gfx_rom;
	count = g_cps1.gfx_rom_size / 4u;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t raw = words[i];
		uint32_t packed = cps1_spread4[raw & 0xFFu] | (cps1_spread4[(raw >> 8) & 0xFFu] << 1) | (cps1_spread4[(raw >> 16) & 0xFFu] << 2) | (cps1_spread4[(raw >> 24) & 0xFFu] << 3);

		words[i] = packed;
	}
}

void cps1_video_reset(void) {
	cps1_raw_palette_pages = 0;
	cps1_palette_version++;
	if (cps1_palette_version == 0) {
		cps1_palette_version = 1;
		memset(cps1_pair_version, 0, sizeof(cps1_pair_version));
	}
	memset(cps1_fg_prio, 0, sizeof(cps1_fg_prio));
	memset(cps1_blank_cache_l1, 0, sizeof(cps1_blank_cache_l1));
	memset(cps1_blank_cache_l2, 0, sizeof(cps1_blank_cache_l2));
	memset(cps1_blank_cache_l3, 0, sizeof(cps1_blank_cache_l3));
	cps1_init_spread_table();
}

/* Rebuild the per-group pen priority tables from the CPS-B priority masks.
   A tile pen has foreground priority over sprites when its CPS-B mask bit is set. */
static void cps1_update_priority_tables(void) {
	const Cps1MachineConfig* cfg = g_cps1.config;

	if (cfg == NULL) {
		return;
	}
	for (int group = 0; group < 4; group++) {
		uint16_t priority_mask = g_cps1.cps_b_regs[cfg->priority[group] >> 1];

		for (int pen = 0; pen < 16; pen++) {
			cps1_pri_table[group][pen] = (uint8_t)((priority_mask >> pen) & 1u);
		}
	}
}

void cps1_update_video_bases(void) {
	g_cps1.obj_word_base = cps1_base_word(CPS1_OBJ_BASE_REG, 0x800u);
	g_cps1.scroll_word_base[0] = cps1_base_word(CPS1_SCROLL1_BASE_REG, 0x4000u);
	g_cps1.scroll_word_base[1] = cps1_base_word(CPS1_SCROLL2_BASE_REG, 0x4000u);
	g_cps1.scroll_word_base[2] = cps1_base_word(CPS1_SCROLL3_BASE_REG, 0x4000u);
	g_cps1.other_word_base = cps1_base_word(CPS1_OTHER_BASE_REG, 0x800u);

	g_cps1.scroll_x[0] = g_cps1.cps_a_regs[CPS1_SCROLL1_X_REG];
	g_cps1.scroll_y[0] = g_cps1.cps_a_regs[CPS1_SCROLL1_Y_REG];
	g_cps1.scroll_x[1] = g_cps1.cps_a_regs[CPS1_SCROLL2_X_REG];
	g_cps1.scroll_y[1] = g_cps1.cps_a_regs[CPS1_SCROLL2_Y_REG];
	g_cps1.scroll_x[2] = g_cps1.cps_a_regs[CPS1_SCROLL3_X_REG];
	g_cps1.scroll_y[2] = g_cps1.cps_a_regs[CPS1_SCROLL3_Y_REG];

	g_cps1.star_x[0] = g_cps1.cps_a_regs[CPS1_STARS1_X_REG];
	g_cps1.star_y[0] = g_cps1.cps_a_regs[CPS1_STARS1_Y_REG];
	g_cps1.star_x[1] = g_cps1.cps_a_regs[CPS1_STARS2_X_REG];
	g_cps1.star_y[1] = g_cps1.cps_a_regs[CPS1_STARS2_Y_REG];

	g_cps1.video_control = g_cps1.cps_a_regs[CPS1_VIDEOCONTROL_REG];
	g_cps1.flip_screen = (uint8_t)((g_cps1.video_control >> 15) & 1u);
	{
		const Cps1MachineConfig* cfg = g_cps1.config;

		if (cfg == NULL) {
			g_cps1.layer_control = 0;
			g_cps1.layer_enabled[0] = 0;
			g_cps1.layer_enabled[1] = 0;
			g_cps1.layer_enabled[2] = 0;
			return;
		}
		g_cps1.layer_control = g_cps1.cps_b_regs[cfg->layer_control >> 1];
		g_cps1.layer_enabled[0] = ((g_cps1.layer_control & cfg->layer_enable_mask[0]) != 0);
		g_cps1.layer_enabled[1] = ((g_cps1.layer_control & cfg->layer_enable_mask[1]) != 0) && ((g_cps1.video_control & 0x04u) != 0);
		g_cps1.layer_enabled[2] = ((g_cps1.layer_control & cfg->layer_enable_mask[2]) != 0) && ((g_cps1.video_control & 0x08u) != 0);
	}
}

void cps1_latch_sprites(void) {
	uint32_t base = g_cps1.obj_word_base;

	if (base > (0x18000u - 0x400u)) {
		base = 0x18000u - 0x400u;
	}
	memcpy(g_cps1.obj_buf, &g_cps1.gfxram[base], sizeof(g_cps1.obj_buf));
}

void cps1_rebuild_palette(void) {
	uint32_t base = cps1_base_word(CPS1_PALETTE_BASE_REG, 0x400u);
	const uint16_t* start = &g_cps1.gfxram[base];
	const uint16_t* src = start;
	uint16_t ctrl = (g_cps1.config != NULL) ? g_cps1.cps_b_regs[g_cps1.config->palette_control >> 1] : 0x3fu;

	for (int page = 0; page < 6; page++) {
		if ((ctrl & (1u << page)) != 0) {
			if ((cps1_raw_palette_pages & (1u << page)) == 0) {
				for (int offset = 0; offset < 0x200; offset++) {
					uint16_t palette = *src++;

					cps1_raw_palette[page * 0x200 + offset] = palette;
					g_cps1.palette_rgb[page * 0x200 + offset] = cps1_palette_rgb555(palette);
				}
				cps1_raw_palette_pages |= (uint8_t)(1u << page);
			} else {
				for (int offset = 0; offset < 0x200; offset++) {
					uint16_t palette = *src++;
					int index = page * 0x200 + offset;

					if (palette != cps1_raw_palette[index]) {
						cps1_raw_palette[index] = palette;
						g_cps1.palette_rgb[index] = cps1_palette_rgb555(palette);
					}
				}
			}
		} else if (src != start) {
			src += 0x200;
		}
	}
	cps1_palette_version++;
	if (cps1_palette_version == 0) {
		cps1_palette_version = 1;
		memset(cps1_pair_version, 0, sizeof(cps1_pair_version));
	}
}

static int cps1_map_tile_code(int layer, uint16_t code) {
	const Cps1MachineConfig* cfg = g_cps1.config;

	if (layer == 1) {
		return (int)code;
	}
	if (layer == 2) {
		uint16_t max_code = (cfg != NULL) ? cfg->layer2_max_code : 0x8000u;

		return (code < max_code) ? (int)code : -1;
	}
	{
		uint16_t masked = (uint16_t)(code & 0x3FFFu);
		uint16_t max_code = (cfg != NULL) ? cfg->layer3_max_code : 0x2000u;

		return (masked < max_code) ? (int)masked : -1;
	}
}

static int cps1_tile_index(int layer, int col, int row) {
	if (layer == 1) {
		return (row & 0x1F) + ((col & 0x3F) << 5) + ((row & 0x20) << 6);
	}
	if (layer == 2) {
		return (row & 0x0F) + ((col & 0x3F) << 4) + ((row & 0x30) << 6);
	}
	return (row & 0x07) + ((col & 0x3F) << 3) + ((row & 0x38) << 6);
}

CPS1_FAST_INLINE uint32_t cps1_decode_group(const uint8_t* src) {
	return *(const uint32_t*)src;
}

CPS1_FAST_INLINE uint32_t cps1_nibble_reverse(uint32_t value) {
	value = ((value & 0x0000FFFFu) << 16) | (value >> 16);
	value = ((value & 0x00FF00FFu) << 8) | ((value >> 8) & 0x00FF00FFu);
	value = ((value & 0x0F0F0F0Fu) << 4) | ((value >> 4) & 0x0F0F0F0Fu);
	return value;
}

/* Returns 1 if every pixel is pen 15 (transparent), 2 if mixed, 3 if fully opaque. */
static int cps1_tile_state(int layer, int code, int gfxset, uint32_t gfx_offset) {
	const uint8_t* gfx = g_cps1.gfx_rom;
	uint8_t* cache;
	uint32_t index;
	uint32_t shift;
	uint32_t state;
	int blank = 1;
	int has_transparent = 0;

	if (layer == 1) {
		cache = cps1_blank_cache_l1;
		index = ((uint32_t)code << 1) | (uint32_t)(gfxset != 0);
	} else if (layer == 2) {
		cache = cps1_blank_cache_l2;
		index = (uint32_t)code;
	} else {
		cache = cps1_blank_cache_l3;
		index = (uint32_t)code;
	}
	shift = (index & 3u) * 2u;
	state = (uint32_t)(cache[index >> 2] >> shift) & 3u;
	if (state != 0) {
		return (int)state;
	}

	if (layer == 1) {
		for (int y = 0; y < 8; y++) {
			uint32_t p = *(const uint32_t*)(gfx + gfx_offset + (uint32_t)y * 8u);

			if (p != 0xFFFFFFFFu) {
				blank = 0;
			}
			if ((((~p) - 0x11111111u) & p & 0x88888888u) != 0) {
				has_transparent = 1;
			}
			if (!blank && has_transparent) {
				break;
			}
		}
	} else {
		int group_count = (layer == 2) ? 32 : 128;
		const uint8_t* p = gfx + gfx_offset;

		for (int i = 0; i < group_count; i++, p += 4) {
			uint32_t v = *(const uint32_t*)p;

			if (v != 0xFFFFFFFFu) {
				blank = 0;
			}
			if ((((~v) - 0x11111111u) & v & 0x88888888u) != 0) {
				has_transparent = 1;
			}
			if (!blank && has_transparent) {
				break;
			}
		}
	}

	state = blank ? 1u : (has_transparent ? 2u : 3u);
	cache[index >> 2] = (uint8_t)((cache[index >> 2] & ~(3u << shift)) | (state << shift));
	return (int)state;
}

CPS1_FAST_INLINE void cps1_blit_opaque_full(uint16_t* dst, uint8_t* pri, const uint8_t* pri_tbl, const uint16_t* palette, uint32_t packed) {
	uint32_t p = packed;

	if (pri_tbl == NULL) {
		for (int x = 0; x < 8; x++) {
			dst[x] = palette[p & 0xFu];
			p >>= 4;
		}
	} else {
		for (int x = 0; x < 8; x++) {
			uint32_t pen = p & 0xFu;

			p >>= 4;
			dst[x] = palette[pen];
			pri[x] = pri_tbl[pen];
		}
	}
}

CPS1_FAST_INLINE void cps1_write_pairs_table(uint16_t* dst, const uint32_t* pair_tbl, uint32_t packed) {
	uint32_t* d32 = (uint32_t*)dst;

	d32[0] = pair_tbl[packed & 0xFFu];
	d32[1] = pair_tbl[(packed >> 8) & 0xFFu];
	d32[2] = pair_tbl[(packed >> 16) & 0xFFu];
	d32[3] = pair_tbl[packed >> 24];
}

CPS1_FAST_INLINE void cps1_blit_opaque_pairs(uint16_t* dst, uint8_t* pri, const uint8_t* pri_tbl, const uint16_t* palette, const uint32_t* pair_tbl, uint32_t packed) {
	uint32_t* d32 = (uint32_t*)dst;
	uint32_t p = packed;

	if (pri_tbl == NULL) {
		cps1_write_pairs_table(dst, pair_tbl, packed);
	} else {
		for (int x = 0; x < 8; x += 2) {
			uint32_t pen0 = p & 0xFu;
			uint32_t pen1 = (p >> 4) & 0xFu;

			p >>= 8;
			d32[x >> 1] = pair_tbl[(pen0) | (pen1 << 4)];
			pri[x] = pri_tbl[pen0];
			pri[x + 1] = pri_tbl[pen1];
		}
	}
}

CPS1_FAST_INLINE void cps1_write_opaque_pairs(uint16_t* dst, const uint32_t* pair_tbl, uint32_t packed) {
	cps1_write_pairs_table(dst, pair_tbl, packed);
}

CPS1_FAST_INLINE void cps1_write_opaque_words(uint16_t* dst, const uint16_t* palette, uint32_t packed) {
	for (int x = 0; x < 8; x++) {
		dst[x] = palette[packed & 0xFu];
		packed >>= 4;
	}
}

CPS1_FAST_INLINE void cps1_blit_group_full(uint16_t* dst, uint8_t* pri, const uint8_t* pri_tbl, const uint16_t* palette, const uint32_t* pair_tbl, uint32_t packed, int pairs) {
	if (packed == 0xFFFFFFFFu) {
		if ((pri_tbl != NULL) && (pri_tbl[15] != 0)) {
			memset(pri, 1, 8);
		}
		return;
	}
	if (pri_tbl == NULL) {
		if (pairs) {
			uint32_t p = packed;
			uint32_t* d32 = (uint32_t*)dst;

			for (int g = 0; g < 4; g++) {
				uint32_t b = p & 0xFFu;
				uint32_t m = cps1_pair_mask[b];

				p >>= 8;
				if (m == 3u) {
					d32[g] = pair_tbl[b];
				} else if (m == 1u) {
					dst[g * 2] = (uint16_t)pair_tbl[b];
				} else if (m == 2u) {
					dst[g * 2 + 1] = (uint16_t)(pair_tbl[b] >> 16);
				}
			}
			return;
		}
		for (int x = 0; x < 8; x++) {
			uint32_t pen = packed & 0xFu;

			packed >>= 4;
			if (pen != 15u) {
				dst[x] = palette[pen];
			}
		}
	} else {
		for (int x = 0; x < 8; x++) {
			uint32_t pen = packed & 0xFu;

			packed >>= 4;
			pri[x] = pri_tbl[pen];
			if (pen != 15u) {
				dst[x] = palette[pen];
			}
		}
	}
}

CPS1_FAST_INLINE void cps1_blit_group_partial(uint16_t* dst, uint8_t* pri, const uint8_t* pri_tbl, const uint16_t* palette, uint32_t packed, int x0, int x1) {
	if (pri_tbl == NULL) {
		for (int x = x0; x < x1; x++) {
			uint32_t pen = (packed >> (4 * x)) & 0xFu;

			if (pen != 15u) {
				dst[x] = palette[pen];
			}
		}
	} else {
		for (int x = x0; x < x1; x++) {
			uint32_t pen = (packed >> (4 * x)) & 0xFu;

			pri[x] = pri_tbl[pen];
			if (pen != 15u) {
				dst[x] = palette[pen];
			}
		}
	}
}

CPS1_FAST_INLINE void cps1_blit_fast_row(uint16_t* dst, const uint16_t* pal, const uint32_t* pair_tbl, const uint8_t* row, int groups, int hflip, int pairs) {
	const uint32_t* src = (const uint32_t*)row;

	if (groups == 4) {
		if (pairs) {
			if (!hflip) {
				cps1_write_opaque_pairs(dst + 0, pair_tbl, src[0]);
				cps1_write_opaque_pairs(dst + 8, pair_tbl, src[1]);
				cps1_write_opaque_pairs(dst + 16, pair_tbl, src[2]);
				cps1_write_opaque_pairs(dst + 24, pair_tbl, src[3]);
			} else {
				cps1_write_opaque_pairs(dst + 0, pair_tbl, cps1_nibble_reverse(src[3]));
				cps1_write_opaque_pairs(dst + 8, pair_tbl, cps1_nibble_reverse(src[2]));
				cps1_write_opaque_pairs(dst + 16, pair_tbl, cps1_nibble_reverse(src[1]));
				cps1_write_opaque_pairs(dst + 24, pair_tbl, cps1_nibble_reverse(src[0]));
			}
		} else if (!hflip) {
			cps1_write_opaque_words(dst + 0, pal, src[0]);
			cps1_write_opaque_words(dst + 8, pal, src[1]);
			cps1_write_opaque_words(dst + 16, pal, src[2]);
			cps1_write_opaque_words(dst + 24, pal, src[3]);
		} else {
			cps1_write_opaque_words(dst + 0, pal, cps1_nibble_reverse(src[3]));
			cps1_write_opaque_words(dst + 8, pal, cps1_nibble_reverse(src[2]));
			cps1_write_opaque_words(dst + 16, pal, cps1_nibble_reverse(src[1]));
			cps1_write_opaque_words(dst + 24, pal, cps1_nibble_reverse(src[0]));
		}
	} else if (groups == 2) {
		if (pairs) {
			if (!hflip) {
				cps1_write_opaque_pairs(dst + 0, pair_tbl, src[0]);
				cps1_write_opaque_pairs(dst + 8, pair_tbl, src[1]);
			} else {
				cps1_write_opaque_pairs(dst + 0, pair_tbl, cps1_nibble_reverse(src[1]));
				cps1_write_opaque_pairs(dst + 8, pair_tbl, cps1_nibble_reverse(src[0]));
			}
		} else if (!hflip) {
			cps1_write_opaque_words(dst + 0, pal, src[0]);
			cps1_write_opaque_words(dst + 8, pal, src[1]);
		} else {
			cps1_write_opaque_words(dst + 0, pal, cps1_nibble_reverse(src[1]));
			cps1_write_opaque_words(dst + 8, pal, cps1_nibble_reverse(src[0]));
		}
	} else {
		uint32_t v = src[0];

		if (hflip) {
			v = cps1_nibble_reverse(v);
		}
		if (pairs) {
			cps1_write_opaque_pairs(dst, pair_tbl, v);
		} else {
			cps1_write_opaque_words(dst, pal, v);
		}
	}
}

#define CPS1_RENDER_BAND_ROWS 16
#define CPS1_SPRITE_BAND_MAX 512
#define CPS1_SPRITE_LIST_MAX 512

typedef struct
{
	int layer;
	int shift;
	int tile_size;
	int groups;
	int row_stride;
	int cols;
	int rows;
	int start_x;
	int start_y;
	int start_col;
	int start_row;
	int sy;
	int current_ty;
	int current_prepare;
	int prepared;
	int enabled;
	int pairs_ok;
	uint32_t gfx_size;
	uint32_t scroll_base;
	uint32_t color_base;
	const uint8_t* gfx;
	cps1_tile_desc_t tiles[CPS1_TILE_DESC_MAX];
	uint8_t active[CPS1_TILE_DESC_MAX];
	int active_count;
} cps1_layer_state_t;

typedef struct
{
	const uint16_t* palette;
	uint32_t gfx_offset;
	int16_t sx;
	int16_t sy;
	int16_t px0;
	int16_t px1;
	uint8_t flipx;
	uint8_t flipy;
} cps1_sprite_tile_t;

static cps1_layer_state_t cps1_layers[3];
static cps1_sprite_tile_t cps1_flat_sprites[CPS1_SPRITE_LIST_MAX];
static cps1_sprite_tile_t cps1_band_sprites[CPS1_SPRITE_BAND_MAX];
#if defined(_MSC_VER)
static __declspec(align(8)) uint8_t cps1_row_prio[CPS1_SCREEN_WIDTH];
#else
static uint8_t cps1_row_prio[CPS1_SCREEN_WIDTH] __attribute__((aligned(8)));
#endif

static void cps1_layer_init(cps1_layer_state_t* st, int layer, int pair_ok) {
	st->layer = layer;
	st->shift = (layer == 1) ? 3 : (layer == 2) ? 4

												: 5;
	st->tile_size = 1 << st->shift;
	st->groups = (layer == 1) ? 1 : (layer == 2) ? 2

												 : 4;
	st->row_stride = (layer == 3) ? 16 : 8;
	st->pairs_ok = pair_ok;
	st->enabled = 0;
	st->prepared = 0;
	st->current_ty = -1;
	st->current_prepare = -1;
	st->active_count = 0;
	if (!g_cps1.layer_enabled[layer - 1]) {
		return;
	}
	if ((g_cps1.gfx_rom == NULL) || (g_cps1.gfx_rom_size < CPS1_GFX_SIZE)) {
		return;
	}
	st->enabled = 1;
	st->gfx = g_cps1.gfx_rom;
	st->gfx_size = g_cps1.gfx_rom_size;
	{
		int scrollx = g_cps1.scroll_x[layer - 1];
		int scrolly = g_cps1.scroll_y[layer - 1];
		uint32_t world_x0 = (uint32_t)(scrollx + CPS1_RAW_X_OFFSET) & (uint32_t)(st->tile_size * 64 - 1);
		uint32_t world_y0 = (uint32_t)(scrolly + CPS1_RAW_Y_OFFSET) & (uint32_t)(st->tile_size * 64 - 1);

		st->start_x = -(int)(world_x0 & (uint32_t)(st->tile_size - 1));
		st->start_y = -(int)(world_y0 & (uint32_t)(st->tile_size - 1));
		st->start_col = (int)((world_x0 >> st->shift) & 63u);
		st->start_row = (int)((world_y0 >> st->shift) & 63u);
	}
	st->scroll_base = g_cps1.scroll_word_base[layer - 1];
	st->color_base = (layer == 1) ? 0x20u : (layer == 2) ? 0x40u

														 : 0x60u;
	st->cols = (CPS1_SCREEN_WIDTH - st->start_x + st->tile_size - 1) / st->tile_size;
	if (st->cols > CPS1_TILE_DESC_MAX) {
		st->cols = CPS1_TILE_DESC_MAX;
	}
	st->rows = (CPS1_SCREEN_HEIGHT - st->start_y + st->tile_size - 1) / st->tile_size;
}

static CPS1_NOINLINE void cps1_layer_prepare(cps1_layer_state_t* st, int ty, int prepare_high) {
	int layer = st->layer;
	int tile_size = st->tile_size;
	int row_stride = st->row_stride;
	int row = (st->start_row + ty) & 63;
	int sy = st->start_y + ty * tile_size;

	st->sy = sy;
	st->current_ty = ty;
	st->current_prepare = prepare_high;
	st->active_count = 0;
	for (int tx = 0; tx < st->cols; tx++) {
		int col = (st->start_col + tx) & 63;
		int sx = st->start_x + tx * tile_size;
		cps1_tile_desc_t* desc = &st->tiles[tx];
		int tile_index = cps1_tile_index(layer, col, row);
		uint32_t entry = st->scroll_base + (uint32_t)tile_index * 2u;

		desc->valid = 0;
		desc->opaque = 0;
		desc->pairs = 0;
		desc->fast = 0;
		desc->pri_tbl = NULL;
		desc->sx = (int16_t)sx;
		desc->px0 = (int16_t)((sx < 0) ? -sx : 0);
		desc->px1 = (int16_t)((sx + tile_size > CPS1_SCREEN_WIDTH) ? (CPS1_SCREEN_WIDTH - sx) : tile_size);
		if (desc->px0 >= desc->px1) {
			continue;
		}
		if ((entry + 1u) >= 0x18000u) {
			continue;
		}
		{
			uint16_t raw_code = g_cps1.gfxram[entry];
			uint16_t attr = g_cps1.gfxram[entry + 1u];
			int code = cps1_map_tile_code(layer, raw_code);
			int group = (attr >> 7) & 3;

			if (prepare_high) {
				uint16_t pri_reg = (g_cps1.config != NULL) ? g_cps1.cps_b_regs[g_cps1.config->priority[group] >> 1] : 0;

				if (pri_reg != 0) {
					desc->pri_tbl = cps1_pri_table[group];
				}
			}
			if (code < 0) {
				continue;
			}
			{
				uint32_t gfx_offset;
				int gfxset = (layer == 1) ? ((col & 1) != 0) : 0;

				if (layer == 1) {
					gfx_offset = (uint32_t)code * 64u + (uint32_t)(gfxset ? 4 : 0);

				} else if (layer == 2) {
					gfx_offset = (uint32_t)code * 128u;

				} else {
					gfx_offset = (uint32_t)code * 512u;
				}
				if ((gfx_offset + (uint32_t)tile_size * (uint32_t)row_stride) > st->gfx_size) {
					continue;
				}
				{
					int tile_state = cps1_tile_state(layer, code, gfxset, gfx_offset);

					if (tile_state == 1) {
						continue;
					}
					desc->opaque = (uint8_t)(tile_state == 3);
				}
				{
					uint32_t pal_index = st->color_base + (uint32_t)(attr & 0x1Fu);

					desc->palette = &g_cps1.palette_rgb[pal_index << 4];
					if (pal_index < 128u) {
						if (cps1_pair_version[pal_index] != cps1_palette_version) {
							cps1_build_pair_table((int)pal_index);
						}
						desc->pair_tbl = cps1_pair_table[pal_index];
					} else {
						desc->pair_tbl = NULL;
					}
				}
				desc->gfx_offset = gfx_offset;
				desc->hflip = (uint8_t)((attr & 0x20u) != 0);
				desc->vflip = (uint8_t)((attr & 0x40u) != 0);
				desc->pairs = (uint8_t)(st->pairs_ok && ((sx & 1) == 0));
				desc->fast = (uint8_t)(desc->opaque && (desc->px0 == 0) && (desc->px1 == tile_size) && (desc->pri_tbl == NULL));
				desc->valid = 1;
			}
		}
	}
	for (int tx = 0; tx < st->cols; tx++) {
		const cps1_tile_desc_t* d = &st->tiles[tx];

		if (d->valid || ((d->pri_tbl != NULL) && (d->pri_tbl[15] != 0))) {
			st->active[st->active_count++] = (uint8_t)tx;
		}
	}
	st->prepared = 1;
}

static CPS1_NOINLINE void cps1_layer_draw_row(cps1_layer_state_t* st, int y, uint16_t* dst_row, int prepare_high) {
	int ty;
	int py;
	uint8_t* pri_row = cps1_row_prio;

	if (!st->enabled) {
		return;
	}
	ty = (y - st->start_y) >> st->shift;
	if ((ty < 0) || (ty >= st->rows)) {
		return;
	}
	if (!st->prepared || (st->current_ty != ty) || (st->current_prepare != prepare_high)) {
		cps1_layer_prepare(st, ty, prepare_high);
	}
	if (st->active_count == 0) {
		return;
	}
	py = y - st->sy;
	for (int ai = 0; ai < st->active_count; ai++) {
		const cps1_tile_desc_t* desc = &st->tiles[st->active[ai]];

		if (!desc->valid) {
			if ((desc->pri_tbl != NULL) && (desc->pri_tbl[15] != 0)) {
				memset(pri_row + desc->sx + desc->px0, 1, (size_t)(desc->px1 - desc->px0));
			}
			continue;
		}
		if (desc->fast) {
			int y2 = desc->vflip ? (st->tile_size - 1 - py) : py;
			const uint8_t* gfx_row = st->gfx + desc->gfx_offset + (uint32_t)y2 * (uint32_t)st->row_stride;

			cps1_blit_fast_row(dst_row + desc->sx, desc->palette, desc->pair_tbl, gfx_row, st->groups, desc->hflip, desc->pairs);
			continue;
		}
		{
			int tile_size = st->tile_size;
			int y2 = desc->vflip ? (tile_size - 1 - py) : py;
			const uint8_t* gfx_row = st->gfx + desc->gfx_offset + (uint32_t)y2 * (uint32_t)st->row_stride;
			int og0 = desc->px0 >> 3;
			int og1 = (desc->px1 - 1) >> 3;

			for (int og = og0; og <= og1; og++) {
				int sg = desc->hflip ? (st->groups - 1 - og) : og;
				const uint8_t* src = gfx_row + sg * 4;
				int gx = desc->sx + (og << 3);
				int j0 = (desc->px0 > (og << 3)) ? (desc->px0 - (og << 3)) : 0;
				int j1 = (desc->px1 < ((og << 3) + 8)) ? (desc->px1 - (og << 3)) : 8;
				uint32_t packed;

				if (desc->opaque) {
					packed = cps1_decode_group(src);
					if (desc->hflip) {
						packed = cps1_nibble_reverse(packed);
					}
					if ((j0 == 0) && (j1 == 8)) {
						if (desc->pairs) {
							cps1_blit_opaque_pairs(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, desc->pair_tbl, packed);

						} else {
							cps1_blit_opaque_full(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed);
						}

					} else {
						cps1_blit_group_partial(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed, j0, j1);
					}

				} else {
					uint32_t has_transparent;

					packed = cps1_decode_group(src);
					if (packed == 0xFFFFFFFFu) {
						if ((desc->pri_tbl != NULL) && (desc->pri_tbl[15] != 0)) {
							memset(pri_row + gx + j0, 1, (size_t)(j1 - j0));
						}
						continue;
					}
					has_transparent = (((~packed) - 0x11111111u) & packed & 0x88888888u) != 0;
					if (desc->hflip) {
						packed = cps1_nibble_reverse(packed);
					}
					if ((j0 == 0) && (j1 == 8)) {
						if (!has_transparent) {
							if (desc->pairs) {
								cps1_blit_opaque_pairs(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, desc->pair_tbl, packed);

							} else {
								cps1_blit_opaque_full(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed);
							}

						} else {
							cps1_blit_group_full(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, desc->pair_tbl, packed, desc->pairs);
						}

					} else {
						cps1_blit_group_partial(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed, j0, j1);
					}
				}
			}
		}
	}
}

static int cps1_sprite_tile_init(cps1_sprite_tile_t* t, int code, int color, int flipx, int flipy, int raw_sx, int raw_sy, int sprite_max_code) {
	int sx;
	int sy;
	int px0;
	int px1;
	int py0;
	int py1;

	if ((code < 0) || (code >= sprite_max_code)) {
		return 0;
	}
	sx = (raw_sx & 0x1FF) - CPS1_RAW_X_OFFSET;
	sy = (raw_sy & 0x1FF) - CPS1_RAW_Y_OFFSET;
	px0 = (sx < 0) ? -sx : 0;
	px1 = (sx + 16 > CPS1_SCREEN_WIDTH) ? (CPS1_SCREEN_WIDTH - sx) : 16;
	py0 = (sy < 0) ? -sy : 0;
	py1 = (sy + 16 > CPS1_SCREEN_HEIGHT) ? (CPS1_SCREEN_HEIGHT - sy) : 16;
	if ((px0 >= px1) || (py0 >= py1)) {
		return 0;
	}
	t->palette = &g_cps1.palette_rgb[(uint32_t)color << 4];
	t->gfx_offset = (uint32_t)code * 128u;
	t->sx = (int16_t)sx;
	t->sy = (int16_t)sy;
	t->px0 = (int16_t)px0;
	t->px1 = (int16_t)px1;
	t->flipx = (uint8_t)flipx;
	t->flipy = (uint8_t)flipy;
	return 1;
}

static void cps1_sprite_draw_row_at(const cps1_sprite_tile_t* t, const uint8_t* gfx, int row, uint16_t* dst_row) {
	int py = row - t->sy;
	int y;
	const uint8_t* gfx_row;
	int og0;
	int og1;
	uint8_t* pri_row = cps1_row_prio;

	if ((unsigned)py >= 16u) {
		return;
	}
	y = t->flipy ? (15 - py) : py;
	gfx_row = gfx + t->gfx_offset + (uint32_t)y * 8u;
	og0 = t->px0 >> 3;
	og1 = (t->px1 - 1) >> 3;
	for (int og = og0; og <= og1; og++) {
		int sg = t->flipx ? (1 - og) : og;
		uint32_t packed = cps1_decode_group(gfx_row + sg * 4);
		int gx = t->sx + (og << 3);
		int j0 = (t->px0 > (og << 3)) ? (t->px0 - (og << 3)) : 0;
		int j1 = (t->px1 < ((og << 3) + 8)) ? (t->px1 - (og << 3)) : 8;

		if (t->flipx) {
			packed = cps1_nibble_reverse(packed);
		}
		if (packed == 0xFFFFFFFFu) {
			continue;
		}
		if ((j0 == 0) && (j1 == 8)) {
			uint16_t* dst = dst_row + gx;
			uint8_t* pri = pri_row + gx;

			for (int x = 0; x < 8; x++) {
				uint32_t pen = packed & 0xFu;

				packed >>= 4;
				if (pen != 15u) {
					if (pri[x] == 0) {
						dst[x] = t->palette[pen];
					}
					pri[x] = 31;
				}
			}

		} else {
			uint16_t* dst = dst_row + gx;
			uint8_t* pri = pri_row + gx;

			for (int x = j0; x < j1; x++) {
				uint32_t pen = (packed >> (4 * x)) & 0xFu;

				if (pen != 15u) {
					if (pri[x] == 0) {
						dst[x] = t->palette[pen];
					}
					pri[x] = 31;
				}
			}
		}
	}
}

static void cps1_draw_sprites_row_scan(int row, int last_offset, const uint8_t* gfx, int sprite_max_code, uint16_t* framebuffer, int stride) {
	for (int offset = 0; offset <= last_offset; offset += 4) {
		int x = g_cps1.obj_buf[offset + 0];
		int y = g_cps1.obj_buf[offset + 1];
		int code = g_cps1.obj_buf[offset + 2];
		int attr = g_cps1.obj_buf[offset + 3];
		int color = attr & 0x1F;
		int flipx = (attr & 0x20) != 0;
		int flipy = (attr & 0x40) != 0;

		if ((attr & 0xFF00) != 0) {
			int nx = ((attr & 0x0F00) >> 8) + 1;
			int ny = ((attr & 0xF000) >> 12) + 1;

			for (int nys = 0; nys < ny; nys++) {
				int sy = (y + nys * 16) & 0x1FF;

				for (int nxs = 0; nxs < nx; nxs++) {
					int sx = (x + nxs * 16) & 0x1FF;
					int cell_code;

					if (flipy) {
						if (flipx) {
							cell_code = (code & ~0x0F) + ((code + (nx - 1) - nxs) & 0x0F) + 0x10 * (ny - 1 - nys);

						} else {
							cell_code = (code & ~0x0F) + ((code + nxs) & 0x0F) + 0x10 * (ny - 1 - nys);
						}

					} else {
						if (flipx) {
							cell_code = (code & ~0x0F) + ((code + (nx - 1) - nxs) & 0x0F) + 0x10 * nys;

						} else {
							cell_code = (code & ~0x0F) + ((code + nxs) & 0x0F) + 0x10 * nys;
						}
					}
					{
						cps1_sprite_tile_t t;

						if (cps1_sprite_tile_init(&t, cell_code, color, flipx, flipy, sx, sy, sprite_max_code) && (row >= (int)t.sy) && (row < (int)t.sy + 16)) {
							if ((row >= 0) && (row < CPS1_SCREEN_HEIGHT)) {
								cps1_sprite_draw_row_at(&t, gfx, row, framebuffer + (size_t)row * (size_t)stride);
							}
						}
					}
				}
			}

		} else {
			cps1_sprite_tile_t t;

			if (cps1_sprite_tile_init(&t, code, color, flipx, flipy, x, y, sprite_max_code) && (row >= (int)t.sy) && (row < (int)t.sy + 16)) {
				if ((row >= 0) && (row < CPS1_SCREEN_HEIGHT)) {
					cps1_sprite_draw_row_at(&t, gfx, row, framebuffer + (size_t)row * (size_t)stride);
				}
			}
		}
	}
}

static CPS1_NOINLINE int cps1_build_sprite_list(int last_offset, const uint8_t* gfx, int sprite_max_code) {
	int count = 0;

	for (int offset = 0; offset <= last_offset; offset += 4) {
		int x = g_cps1.obj_buf[offset + 0];
		int y = g_cps1.obj_buf[offset + 1];
		int code = g_cps1.obj_buf[offset + 2];
		int attr = g_cps1.obj_buf[offset + 3];
		int color = attr & 0x1F;
		int flipx = (attr & 0x20) != 0;
		int flipy = (attr & 0x40) != 0;

		if ((attr & 0xFF00) != 0) {
			int nx = ((attr & 0x0F00) >> 8) + 1;
			int ny = ((attr & 0xF000) >> 12) + 1;

			for (int nys = 0; nys < ny; nys++) {
				int sy = (y + nys * 16) & 0x1FF;

				for (int nxs = 0; nxs < nx; nxs++) {
					int sx = (x + nxs * 16) & 0x1FF;
					int cell_code;
					cps1_sprite_tile_t t;

					if (flipy) {
						if (flipx) {
							cell_code = (code & ~0x0F) + ((code + (nx - 1) - nxs) & 0x0F) + 0x10 * (ny - 1 - nys);
						} else {
							cell_code = (code & ~0x0F) + ((code + nxs) & 0x0F) + 0x10 * (ny - 1 - nys);
						}
					} else {
						if (flipx) {
							cell_code = (code & ~0x0F) + ((code + (nx - 1) - nxs) & 0x0F) + 0x10 * nys;
						} else {
							cell_code = (code & ~0x0F) + ((code + nxs) & 0x0F) + 0x10 * nys;
						}
					}
					if (!cps1_sprite_tile_init(&t, cell_code, color, flipx, flipy, sx, sy, sprite_max_code)) {
						continue;
					}
					if (count >= CPS1_SPRITE_LIST_MAX) {
						return -1;
					}
					cps1_flat_sprites[count++] = t;
				}
			}
		} else {
			cps1_sprite_tile_t t;

			if (!cps1_sprite_tile_init(&t, code, color, flipx, flipy, x, y, sprite_max_code)) {
				continue;
			}
			if (count >= CPS1_SPRITE_LIST_MAX) {
				return -1;
			}
			cps1_flat_sprites[count++] = t;
		}
	}
	return count;
}

static CPS1_NOINLINE int cps1_filter_sprite_band(int y0, int y1, int flat_count) {
	int count = 0;

	for (int i = 0; i < flat_count; i++) {
		const cps1_sprite_tile_t* t = &cps1_flat_sprites[i];

		if ((t->sy + 16 <= y0) || (t->sy >= y1)) {
			continue;
		}
		cps1_band_sprites[count++] = *t;
	}
	return count;
}

void cps1_render_frame(uint16_t* framebuffer, int stride) {
	int order[4];
	uint16_t background;
	int pair_ok;
	int last_offset = 0x400 - 4;
	const uint8_t* sprite_gfx = g_cps1.gfx_rom;
	int sprite_max_code = (g_cps1.config != NULL) ? (int)g_cps1.config->sprite_max_code : 0x8000;
	int sprites_present = 0;
	int sprite_flat_count = 0;
	int sprite_overflow = 0;

	cps1_init_spread_table();
	pair_ok = ((((uintptr_t)framebuffer) & 3u) == 0) && ((stride & 1) == 0);
	cps1_update_video_bases();
	cps1_update_priority_tables();

	background = g_cps1.palette_rgb[0xBFF];
	order[0] = (g_cps1.layer_control >> 6) & 3;
	order[1] = (g_cps1.layer_control >> 8) & 3;
	order[2] = (g_cps1.layer_control >> 10) & 3;
	order[3] = (g_cps1.layer_control >> 12) & 3;
	for (int i = 0; i < 4; i++) {
		if (order[i] == 0) {
			sprites_present = 1;
		}
	}
	for (int i = 0; i < 3; i++) {
		cps1_layer_init(&cps1_layers[i], i + 1, pair_ok);
	}
	if (sprites_present) {
		if ((sprite_gfx == NULL) || (g_cps1.gfx_rom_size < CPS1_GFX_SIZE)) {
			sprite_gfx = NULL;
		}
		if (sprite_gfx != NULL) {
			for (int offset = 0; offset < 0x400; offset += 4) {
				if ((g_cps1.obj_buf[offset + 3] & 0xFF00u) == 0xFF00u) {
					last_offset = offset - 4;
					break;
				}
			}
			if (last_offset >= 0) {
				sprite_flat_count = cps1_build_sprite_list(last_offset, sprite_gfx, sprite_max_code);
				if (sprite_flat_count < 0) {
					sprite_flat_count = 0;
					sprite_overflow = 1;
				}
			}
		}
	}

	for (int band_y = 0; band_y < CPS1_SCREEN_HEIGHT; band_y += CPS1_RENDER_BAND_ROWS) {
		int band_end = band_y + CPS1_RENDER_BAND_ROWS;
		int sprite_count = 0;

		if (band_end > CPS1_SCREEN_HEIGHT) {
			band_end = CPS1_SCREEN_HEIGHT;
		}
		if (sprites_present && (sprite_gfx != NULL) && !sprite_overflow) {
			sprite_count = cps1_filter_sprite_band(band_y, band_end, sprite_flat_count);
		}
		for (int y = band_y; y < band_end; y++) {
			uint16_t* dst_row = framebuffer + (size_t)y * (size_t)stride;
			uint32_t bg32 = (uint32_t)background | ((uint32_t)background << 16);
			uint64_t bg64 = (uint64_t)bg32 | ((uint64_t)bg32 << 32);
			uint64_t* pri64 = (uint64_t*)(void*)cps1_row_prio;

			for (int x = 0; x < CPS1_SCREEN_WIDTH / 8; x++) {
				pri64[x] = 0;
			}
			if ((((uintptr_t)dst_row) & 7u) == 0u) {
				uint64_t* row64 = (uint64_t*)(void*)dst_row;

				for (int x = 0; x < CPS1_SCREEN_WIDTH / 4; x++) {
					row64[x] = bg64;
				}
			} else {
				uint32_t* row32 = (uint32_t*)dst_row;

				for (int x = 0; x < CPS1_SCREEN_WIDTH / 2; x++) {
					row32[x] = bg32;
				}
			}
			for (int i = 0; i < 4; i++) {
				int layer = order[i];

				if (layer == 0) {
					if (!sprites_present || (sprite_gfx == NULL)) {
						continue;
					}
					if (sprite_overflow) {
						cps1_draw_sprites_row_scan(y, last_offset, sprite_gfx, sprite_max_code, framebuffer, stride);
					} else {
						for (int k = 0; k < sprite_count; k++) {
							const cps1_sprite_tile_t* t = &cps1_band_sprites[k];

							if ((y >= (int)t->sy) && (y < (int)t->sy + 16)) {
								cps1_sprite_draw_row_at(t, sprite_gfx, y, dst_row);
							}
						}
					}
				} else {
					int prepare_high = (i < 3) && (order[i + 1] == 0);

					cps1_layer_draw_row(&cps1_layers[layer - 1], y, dst_row, prepare_high);
				}
			}
		}
	}
}
