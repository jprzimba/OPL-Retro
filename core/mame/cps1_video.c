#include "cps1.h"

#include <string.h>

#if defined(__GNUC__)
	#define CPS1_FAST_INLINE static __attribute__((always_inline)) inline
#elif defined(_MSC_VER)
	#define CPS1_FAST_INLINE static __forceinline
#else
	#define CPS1_FAST_INLINE static inline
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

static uint8_t cps1_fg_prio[CPS1_SCREEN_WIDTH * CPS1_SCREEN_HEIGHT];
static uint32_t cps1_spread4[256];
static int cps1_spread4_ready;
static uint8_t cps1_pri_table[4][16];
/* Per-tile blank (all pen 15) cache: 2 bits per tile code (0 unknown, 1 blank, 2 opaque data). */
static uint8_t cps1_blank_cache_l1[0x20000 / 4];
static uint8_t cps1_blank_cache_l2[0x0c000 / 4];
static uint8_t cps1_blank_cache_l3[0x03000 / 4];

typedef struct
{
	const uint16_t* palette;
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
	int bright = 0x0F + ((palette >> 12) << 1);
	int r = (((palette >> 8) & 0x0F) * 0x11 * bright) / 0x2D;
	int g = (((palette >> 4) & 0x0F) * 0x11 * bright) / 0x2D;
	int b = ((palette & 0x0F) * 0x11 * bright) / 0x2D;

	return (uint16_t)(0x8000u | ((uint16_t)(r >> 3) << 0) | ((uint16_t)(g >> 3) << 5) | ((uint16_t)(b >> 3) << 10));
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
			for (int offset = 0; offset < 0x200; offset++) {
				uint16_t palette = *src++;
				g_cps1.palette_rgb[page * 0x200 + offset] = cps1_palette_rgb555(palette);
			}
		} else if (src != start) {
			src += 0x200;
		}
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

CPS1_FAST_INLINE void cps1_blit_opaque_pairs(uint16_t* dst, uint8_t* pri, const uint8_t* pri_tbl, const uint16_t* palette, uint32_t packed) {
	uint32_t* d32 = (uint32_t*)dst;
	uint32_t p = packed;

	if (pri_tbl == NULL) {
		d32[0] = (uint32_t)palette[p & 0xFu] | ((uint32_t)palette[(p >> 4) & 0xFu] << 16);
		d32[1] = (uint32_t)palette[(p >> 8) & 0xFu] | ((uint32_t)palette[(p >> 12) & 0xFu] << 16);
		d32[2] = (uint32_t)palette[(p >> 16) & 0xFu] | ((uint32_t)palette[(p >> 20) & 0xFu] << 16);
		d32[3] = (uint32_t)palette[(p >> 24) & 0xFu] | ((uint32_t)palette[(p >> 28) & 0xFu] << 16);
	} else {
		for (int x = 0; x < 8; x += 2) {
			uint32_t pen0 = p & 0xFu;
			uint32_t pen1 = (p >> 4) & 0xFu;

			p >>= 8;
			d32[x >> 1] = (uint32_t)palette[pen0] | ((uint32_t)palette[pen1] << 16);
			pri[x] = pri_tbl[pen0];
			pri[x + 1] = pri_tbl[pen1];
		}
	}
}

CPS1_FAST_INLINE void cps1_write_opaque_pairs(uint16_t* dst, const uint16_t* palette, uint32_t packed) {
	uint32_t* d32 = (uint32_t*)dst;

	d32[0] = (uint32_t)palette[packed & 0xFu] | ((uint32_t)palette[(packed >> 4) & 0xFu] << 16);
	d32[1] = (uint32_t)palette[(packed >> 8) & 0xFu] | ((uint32_t)palette[(packed >> 12) & 0xFu] << 16);
	d32[2] = (uint32_t)palette[(packed >> 16) & 0xFu] | ((uint32_t)palette[(packed >> 20) & 0xFu] << 16);
	d32[3] = (uint32_t)palette[(packed >> 24) & 0xFu] | ((uint32_t)palette[(packed >> 28) & 0xFu] << 16);
}

CPS1_FAST_INLINE void cps1_write_opaque_words(uint16_t* dst, const uint16_t* palette, uint32_t packed) {
	for (int x = 0; x < 8; x++) {
		dst[x] = palette[packed & 0xFu];
		packed >>= 4;
	}
}

CPS1_FAST_INLINE void cps1_blit_group_full(uint16_t* dst, uint8_t* pri, const uint8_t* pri_tbl, const uint16_t* palette, uint32_t packed) {
	if (packed == 0xFFFFFFFFu) {
		if ((pri_tbl != NULL) && (pri_tbl[15] != 0)) {
			memset(pri, 1, 8);
		}
		return;
	}
	if (pri_tbl == NULL) {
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

CPS1_FAST_INLINE void cps1_blit_fast_row(uint16_t* dst, const uint16_t* pal, const uint8_t* row, int groups, int hflip, int pairs) {
	const uint32_t* src = (const uint32_t*)row;

	if (groups == 4) {
		if (pairs) {
			if (!hflip) {
				cps1_write_opaque_pairs(dst + 0, pal, src[0]);
				cps1_write_opaque_pairs(dst + 8, pal, src[1]);
				cps1_write_opaque_pairs(dst + 16, pal, src[2]);
				cps1_write_opaque_pairs(dst + 24, pal, src[3]);
			} else {
				cps1_write_opaque_pairs(dst + 0, pal, cps1_nibble_reverse(src[3]));
				cps1_write_opaque_pairs(dst + 8, pal, cps1_nibble_reverse(src[2]));
				cps1_write_opaque_pairs(dst + 16, pal, cps1_nibble_reverse(src[1]));
				cps1_write_opaque_pairs(dst + 24, pal, cps1_nibble_reverse(src[0]));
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
				cps1_write_opaque_pairs(dst + 0, pal, src[0]);
				cps1_write_opaque_pairs(dst + 8, pal, src[1]);
			} else {
				cps1_write_opaque_pairs(dst + 0, pal, cps1_nibble_reverse(src[1]));
				cps1_write_opaque_pairs(dst + 8, pal, cps1_nibble_reverse(src[0]));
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
			cps1_write_opaque_pairs(dst, pal, v);
		} else {
			cps1_write_opaque_words(dst, pal, v);
		}
	}
}

static void cps1_draw_tilemap(int layer, int prepare_high, uint16_t* framebuffer, int stride, int pair_ok) {
	int index = layer - 1;
	int shift = (layer == 1) ? 3 : (layer == 2) ? 4
												: 5;
	int tile_size = 1 << shift;
	int groups = (layer == 1) ? 1 : (layer == 2) ? 2
												 : 4;
	int row_stride = (layer == 3) ? 16 : 8;
	int scrollx;
	int scrolly;
	int start_x;
	int start_y;
	int start_col;
	int start_row;
	int rows;
	int cols;
	uint32_t scroll_base;
	uint32_t color_base;
	uint32_t world_x0;
	uint32_t world_y0;
	const uint8_t* gfx;
	uint32_t gfx_size;
	cps1_tile_desc_t tiles[CPS1_TILE_DESC_MAX];

	if (!g_cps1.layer_enabled[index]) {
		return;
	}
	if ((g_cps1.gfx_rom == NULL) || (g_cps1.gfx_rom_size < CPS1_GFX_SIZE)) {
		return;
	}
	gfx = g_cps1.gfx_rom;
	gfx_size = g_cps1.gfx_rom_size;
	scrollx = g_cps1.scroll_x[index];
	scrolly = g_cps1.scroll_y[index];
	world_x0 = (uint32_t)(scrollx + CPS1_RAW_X_OFFSET) & (uint32_t)(tile_size * 64 - 1);
	world_y0 = (uint32_t)(scrolly + CPS1_RAW_Y_OFFSET) & (uint32_t)(tile_size * 64 - 1);
	start_x = -(int)(world_x0 & (uint32_t)(tile_size - 1));
	start_y = -(int)(world_y0 & (uint32_t)(tile_size - 1));
	start_col = (int)((world_x0 >> shift) & 63u);
	start_row = (int)((world_y0 >> shift) & 63u);
	scroll_base = g_cps1.scroll_word_base[index];
	color_base = (layer == 1) ? 0x20u : (layer == 2) ? 0x40u
													 : 0x60u;

	rows = (CPS1_SCREEN_HEIGHT - start_y + tile_size - 1) / tile_size;
	cols = (CPS1_SCREEN_WIDTH - start_x + tile_size - 1) / tile_size;
	if (cols > CPS1_TILE_DESC_MAX) {
		cols = CPS1_TILE_DESC_MAX;
	}

	for (int ty = 0; ty < rows; ty++) {
		int row = (start_row + ty) & 63;
		int sy = start_y + ty * tile_size;
		int py0 = (sy < 0) ? -sy : 0;
		int py1 = (sy + tile_size > CPS1_SCREEN_HEIGHT) ? (CPS1_SCREEN_HEIGHT - sy) : tile_size;

		if (py0 >= py1) {
			continue;
		}

		for (int tx = 0; tx < cols; tx++) {
			int col = (start_col + tx) & 63;
			int sx = start_x + tx * tile_size;
			cps1_tile_desc_t* desc = &tiles[tx];
			int tile_index = cps1_tile_index(layer, col, row);
			uint32_t entry = scroll_base + (uint32_t)tile_index * 2u;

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
					if ((gfx_offset + (uint32_t)tile_size * (uint32_t)row_stride) > gfx_size) {
						continue;
					}
					{
						int tile_state = cps1_tile_state(layer, code, gfxset, gfx_offset);

						if (tile_state == 1) {
							continue;
						}
						desc->opaque = (uint8_t)(tile_state == 3);
					}
					desc->palette = &g_cps1.palette_rgb[(color_base + (uint32_t)(attr & 0x1Fu)) << 4];
					desc->gfx_offset = gfx_offset;
					desc->hflip = (uint8_t)((attr & 0x20u) != 0);
					desc->vflip = (uint8_t)((attr & 0x40u) != 0);
					desc->pairs = (uint8_t)(pair_ok && ((sx & 1) == 0));
					desc->fast = (uint8_t)(desc->opaque && (desc->px0 == 0) && (desc->px1 == tile_size) && (desc->pri_tbl == NULL));
					desc->valid = 1;
				}
			}
		}

		{
			int active_count = 0;
			uint8_t active[CPS1_TILE_DESC_MAX];

			for (int tx = 0; tx < cols; tx++) {
				const cps1_tile_desc_t* d = &tiles[tx];

				if (d->valid || ((d->pri_tbl != NULL) && (d->pri_tbl[15] != 0))) {
					active[active_count++] = (uint8_t)tx;
				}
			}
			if (active_count == 0) {
				continue;
			}

			for (int py = py0; py < py1; py++) {
				int dy = sy + py;
				uint16_t* dst_row = framebuffer + (size_t)dy * (size_t)stride;
				uint8_t* pri_row = cps1_fg_prio + (size_t)dy * CPS1_SCREEN_WIDTH;

				for (int ai = 0; ai < active_count; ai++) {
					const cps1_tile_desc_t* desc = &tiles[active[ai]];

					if (!desc->valid) {
						if ((desc->pri_tbl != NULL) && (desc->pri_tbl[15] != 0)) {
							memset(pri_row + desc->sx + desc->px0, 1, (size_t)(desc->px1 - desc->px0));
						}
						continue;
					}
					if (desc->fast) {
						int y = desc->vflip ? (tile_size - 1 - py) : py;
						const uint8_t* gfx_row = gfx + desc->gfx_offset + (uint32_t)y * (uint32_t)row_stride;

						cps1_blit_fast_row(dst_row + desc->sx, desc->palette, gfx_row, groups, desc->hflip, desc->pairs);
						continue;
					}
					{
						int y = desc->vflip ? (tile_size - 1 - py) : py;
						const uint8_t* gfx_row = gfx + desc->gfx_offset + (uint32_t)y * (uint32_t)row_stride;
						int og0 = desc->px0 >> 3;
						int og1 = (desc->px1 - 1) >> 3;

						for (int og = og0; og <= og1; og++) {
							int sg = desc->hflip ? (groups - 1 - og) : og;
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
										cps1_blit_opaque_pairs(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed);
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
											cps1_blit_opaque_pairs(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed);
										} else {
											cps1_blit_opaque_full(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed);
										}
									} else {
										cps1_blit_group_full(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed);
									}
								} else {
									cps1_blit_group_partial(dst_row + gx, pri_row + gx, desc->pri_tbl, desc->palette, packed, j0, j1);
								}
							}
						}
					}
				}
			}
		}
	}
}

static void cps1_draw_sprite_tile(int code, int color, int flipx, int flipy, int sx, int sy, uint16_t* framebuffer, int stride) {
	const uint8_t* gfx;
	const uint16_t* palette;
	int px0;
	int px1;
	int py0;
	int py1;

	if ((code < 0) || (code >= ((g_cps1.config != NULL) ? (int)g_cps1.config->sprite_max_code : 0x8000))) {
		return;
	}
	if ((g_cps1.gfx_rom == NULL) || (g_cps1.gfx_rom_size < CPS1_GFX_SIZE)) {
		return;
	}
	gfx = g_cps1.gfx_rom;
	palette = &g_cps1.palette_rgb[(uint32_t)color << 4];
	sx -= CPS1_RAW_X_OFFSET;
	sy -= CPS1_RAW_Y_OFFSET;
	px0 = (sx < 0) ? -sx : 0;
	px1 = (sx + 16 > CPS1_SCREEN_WIDTH) ? (CPS1_SCREEN_WIDTH - sx) : 16;
	py0 = (sy < 0) ? -sy : 0;
	py1 = (sy + 16 > CPS1_SCREEN_HEIGHT) ? (CPS1_SCREEN_HEIGHT - sy) : 16;
	if ((px0 >= px1) || (py0 >= py1)) {
		return;
	}

	for (int py = py0; py < py1; py++) {
		int y = flipy ? (15 - py) : py;
		int dy = sy + py;
		const uint8_t* gfx_row = gfx + (uint32_t)code * 128u + (uint32_t)y * 8u;
		uint16_t* dst_row = framebuffer + (size_t)dy * (size_t)stride;
		uint8_t* pri_row = cps1_fg_prio + (size_t)dy * CPS1_SCREEN_WIDTH;
		int og0 = px0 >> 3;
		int og1 = (px1 - 1) >> 3;

		for (int og = og0; og <= og1; og++) {
			int sg = flipx ? (1 - og) : og;
			uint32_t packed = cps1_decode_group(gfx_row + sg * 4);
			int gx = sx + (og << 3);
			int j0 = (px0 > (og << 3)) ? (px0 - (og << 3)) : 0;
			int j1 = (px1 < ((og << 3) + 8)) ? (px1 - (og << 3)) : 8;

			if (flipx) {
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
							dst[x] = palette[pen];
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
							dst[x] = palette[pen];
						}
						pri[x] = 31;
					}
				}
			}
		}
	}
}

static void cps1_draw_sprites(uint16_t* framebuffer, int stride) {
	int last_offset = 0x400 - 4;

	for (int offset = 0; offset < 0x400; offset += 4) {
		if ((g_cps1.obj_buf[offset + 3] & 0xFF00u) == 0xFF00u) {
			last_offset = offset - 4;
			break;
		}
	}
	for (int offset = 0; offset <= last_offset; offset += 4) {
		int x = g_cps1.obj_buf[offset + 0];
		int y = g_cps1.obj_buf[offset + 1];
		int code = g_cps1.obj_buf[offset + 2];
		int attr = g_cps1.obj_buf[offset + 3];
		int color = attr & 0x1F;
		int flipx = (attr & 0x20) != 0;
		int flipy = (attr & 0x40) != 0;

		if (code >= ((g_cps1.config != NULL) ? (int)g_cps1.config->sprite_max_code : 0x8000)) {
			continue;
		}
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
					cps1_draw_sprite_tile(cell_code, color, flipx, flipy, sx, sy, framebuffer, stride);
				}
			}
		} else {
			cps1_draw_sprite_tile(code, color, flipx, flipy, x & 0x1FF, y & 0x1FF, framebuffer, stride);
		}
	}
}

void cps1_render_frame(uint16_t* framebuffer, int stride) {
	int order[4];
	uint16_t background;
	int pair_ok;

	cps1_init_spread_table();
	pair_ok = ((((uintptr_t)framebuffer) & 3u) == 0) && ((stride & 1) == 0);
	cps1_update_video_bases();
	cps1_update_priority_tables();
	memset(cps1_fg_prio, 0, sizeof(cps1_fg_prio));

	background = g_cps1.palette_rgb[0xBFF];
	{
		uint32_t bg32 = (uint32_t)background | ((uint32_t)background << 16);

		for (int y = 0; y < CPS1_SCREEN_HEIGHT; y++) {
			uint32_t* row32 = (uint32_t*)(framebuffer + (size_t)y * (size_t)stride);

			for (int x = 0; x < CPS1_SCREEN_WIDTH / 2; x++) {
				row32[x] = bg32;
			}
		}
	}

	order[0] = (g_cps1.layer_control >> 6) & 3;
	order[1] = (g_cps1.layer_control >> 8) & 3;
	order[2] = (g_cps1.layer_control >> 10) & 3;
	order[3] = (g_cps1.layer_control >> 12) & 3;

	for (int i = 0; i < 4; i++) {
		int layer = order[i];

		if (layer == 0) {
			cps1_draw_sprites(framebuffer, stride);
		} else {
			int prepare_high = (i < 3) && (order[i + 1] == 0);

			cps1_draw_tilemap(layer, prepare_high, framebuffer, stride, pair_ok);
		}
	}
}
