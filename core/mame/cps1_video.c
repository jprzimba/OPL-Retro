#include "cps1.h"

#include <string.h>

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

#define CPS1_LAYER_CONTROL_INDEX 5
#define CPS1_PALETTE_CONTROL_INDEX 2

static const uint8_t cps1_priority_index[4] = { 6, 7, 0, 1 };
static uint8_t cps1_fg_prio[CPS1_SCREEN_WIDTH * CPS1_SCREEN_HEIGHT];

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

void cps1_video_reset(void) {
	memset(cps1_fg_prio, 0, sizeof(cps1_fg_prio));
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

	g_cps1.layer_control = g_cps1.cps_b_regs[CPS1_LAYER_CONTROL_INDEX];
	g_cps1.video_control = g_cps1.cps_a_regs[CPS1_VIDEOCONTROL_REG];
	g_cps1.flip_screen = (uint8_t)((g_cps1.video_control >> 15) & 1u);

	/* dino's CPS-B-21 QS2 wiring enables all three tile layers together. */
	g_cps1.layer_enabled[0] = ((g_cps1.layer_control & 0x16u) != 0);
	g_cps1.layer_enabled[1] = ((g_cps1.layer_control & 0x16u) != 0) && ((g_cps1.video_control & 0x04u) != 0);
	g_cps1.layer_enabled[2] = ((g_cps1.layer_control & 0x16u) != 0) && ((g_cps1.video_control & 0x08u) != 0);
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
	uint16_t ctrl = g_cps1.cps_b_regs[CPS1_PALETTE_CONTROL_INDEX];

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
	if (layer == 1) {
		return (int)code;
	}
	if (layer == 2) {
		return (code < 0x8000u) ? (int)code : -1;
	}
	{
		uint16_t masked = (uint16_t)(code & 0x3FFFu);
		return (masked < 0x2000u) ? (int)masked : -1;
	}
}

static int cps1_gfx_pixel(int layer, uint32_t code, int x, int y, int gfxset) {
	uint32_t offset;
	int bit;
	uint8_t b0;
	uint8_t b1;
	uint8_t b2;
	uint8_t b3;

	if ((g_cps1.gfx_rom == NULL) || (g_cps1.gfx_rom_size < CPS1_GFX_SIZE)) {
		return 15;
	}
	if (layer == 1) {
		offset = code * 64u + (uint32_t)y * 8u + (uint32_t)(gfxset ? 4 : 0);
		bit = x;
	} else if (layer == 2) {
		offset = code * 128u + (uint32_t)y * 8u + (uint32_t)((x >= 8) ? 4 : 0);
		bit = x & 7;
	} else {
		offset = code * 512u + (uint32_t)y * 16u + (uint32_t)((x >> 3) * 4);
		bit = x & 7;
	}
	if ((offset + 3u) >= g_cps1.gfx_rom_size) {
		return 15;
	}
	bit = 7 - (bit & 7);
	b0 = g_cps1.gfx_rom[offset + 0u];
	b1 = g_cps1.gfx_rom[offset + 1u];
	b2 = g_cps1.gfx_rom[offset + 2u];
	b3 = g_cps1.gfx_rom[offset + 3u];
	return (((b3 >> bit) & 1) << 0) | (((b2 >> bit) & 1) << 1) | (((b1 >> bit) & 1) << 2) | (((b0 >> bit) & 1) << 3);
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

static int cps1_tile_high_priority(int group, int pen) {
	uint16_t reg = g_cps1.cps_b_regs[cps1_priority_index[group & 3]];

	return ((reg >> pen) & 1u) != 0;
}

static void cps1_draw_tilemap(int layer, int prepare_high, uint16_t* framebuffer, int stride) {
	int index = layer - 1;
	int shift = (layer == 1) ? 3 : (layer == 2) ? 4
												: 5;
	int tile_size = 1 << shift;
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

	if (!g_cps1.layer_enabled[index]) {
		return;
	}
	scrollx = g_cps1.scroll_x[index];
	scrolly = g_cps1.scroll_y[index];
	world_x0 = (uint32_t)(-scrollx);
	world_y0 = (uint32_t)(-scrolly);
	start_x = -(int)(world_x0 & (uint32_t)(tile_size - 1));
	start_y = -(int)(world_y0 & (uint32_t)(tile_size - 1));
	start_col = (int)((world_x0 >> shift) & 63u);
	start_row = (int)((world_y0 >> shift) & 63u);
	scroll_base = g_cps1.scroll_word_base[index];
	color_base = (layer == 1) ? 0x20u : (layer == 2) ? 0x40u
													 : 0x60u;

	rows = (CPS1_SCREEN_HEIGHT - start_y + tile_size - 1) / tile_size;
	cols = (CPS1_SCREEN_WIDTH - start_x + tile_size - 1) / tile_size;

	for (int ty = 0; ty < rows; ty++) {
		int row = (start_row + ty) & 63;
		int sy = start_y + ty * tile_size;

		for (int tx = 0; tx < cols; tx++) {
			int col = (start_col + tx) & 63;
			int sx = start_x + tx * tile_size;
			int tile_index = cps1_tile_index(layer, col, row);
			uint32_t entry = scroll_base + (uint32_t)tile_index * 2u;
			uint16_t raw_code;
			uint16_t attr;
			int code;
			int hflip;
			int vflip;
			int group;
			uint32_t scheme;
			int gfxset = (layer == 1) ? ((col & 1) != 0) : 0;

			if ((entry + 1u) >= 0x18000u) {
				continue;
			}
			raw_code = g_cps1.gfxram[entry];
			attr = g_cps1.gfxram[entry + 1u];
			code = cps1_map_tile_code(layer, raw_code);
			if (code < 0) {
				continue;
			}
			hflip = (attr & 0x20u) != 0;
			vflip = (attr & 0x40u) != 0;
			group = (attr >> 7) & 3;
			scheme = color_base + (uint32_t)(attr & 0x1Fu);

			for (int py = 0; py < tile_size; py++) {
				int dy = sy + py;

				if ((dy < 0) || (dy >= CPS1_SCREEN_HEIGHT)) {
					continue;
				}
				for (int px = 0; px < tile_size; px++) {
					int dx = sx + px;
					int x = hflip ? (tile_size - 1 - px) : px;
					int y = vflip ? (tile_size - 1 - py) : py;
					int pen;
					uint32_t color_index;

					if ((dx < 0) || (dx >= CPS1_SCREEN_WIDTH)) {
						continue;
					}
					pen = cps1_gfx_pixel(layer, (uint32_t)code, x, y, gfxset);
					if (pen == 15) {
						continue;
					}
					color_index = (scheme << 4) + (uint32_t)pen;
					framebuffer[(size_t)dy * (size_t)stride + (size_t)dx] = g_cps1.palette_rgb[color_index];
					if (prepare_high && cps1_tile_high_priority(group, pen)) {
						cps1_fg_prio[dy * CPS1_SCREEN_WIDTH + dx] = 1;
					}
				}
			}
		}
	}
}

static void cps1_draw_sprite_tile(int code, int color, int flipx, int flipy, int sx, int sy, uint16_t* framebuffer, int stride) {
	if ((code < 0) || (code >= 0x8000)) {
		return;
	}
	for (int py = 0; py < 16; py++) {
		int dy = sy + py;

		if ((dy < 0) || (dy >= CPS1_SCREEN_HEIGHT)) {
			continue;
		}
		for (int px = 0; px < 16; px++) {
			int dx = sx + px;
			int x = flipx ? (15 - px) : px;
			int y = flipy ? (15 - py) : py;
			int pen;

			if ((dx < 0) || (dx >= CPS1_SCREEN_WIDTH)) {
				continue;
			}
			pen = cps1_gfx_pixel(2, (uint32_t)code, x, y, 0);
			if (pen == 15) {
				continue;
			}
			if (cps1_fg_prio[dy * CPS1_SCREEN_WIDTH + dx] != 0) {
				continue;
			}
			framebuffer[(size_t)dy * (size_t)stride + (size_t)dx] = g_cps1.palette_rgb[((uint32_t)color << 4) + (uint32_t)pen];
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

		if (code >= 0x8000) {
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

	cps1_update_video_bases();
	memset(cps1_fg_prio, 0, sizeof(cps1_fg_prio));

	background = g_cps1.palette_rgb[0xBFF];
	for (int y = 0; y < CPS1_SCREEN_HEIGHT; y++) {
		uint16_t* row = framebuffer + (size_t)y * (size_t)stride;

		for (int x = 0; x < CPS1_SCREEN_WIDTH; x++) {
			row[x] = background;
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

			cps1_draw_tilemap(layer, prepare_high, framebuffer, stride);
		}
	}
}
