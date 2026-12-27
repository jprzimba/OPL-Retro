#include "md.h"
#include "md_sound.h"

#include <string.h>

MDState g_md;

static inline uint16_t vram_read16(uint32_t addr)
{
    addr &= 0xFFFF;
    return ((uint16_t)g_md.vram[addr] << 8) | g_md.vram[(addr + 1) & 0xFFFF];
}

/* One bit per 4-byte VRAM tile row: 1 when the row contains any visible pixel. */
static uint16_t vdp_tile_nonzero[1024];

static inline void vdp_update_tile_row(uint32_t addr)
{
    uint32_t row = (addr & 0xFFFFu) >> 2;
    uint32_t base = row << 2;
    uint16_t bit = (uint16_t)(1u << (row & 15u));
    uint16_t *word = &vdp_tile_nonzero[row >> 4];
    uint8_t any = (uint8_t)(g_md.vram[base] | g_md.vram[base + 1] | g_md.vram[base + 2] | g_md.vram[base + 3]);

    if (any)
        *word |= bit;
    else
        *word &= (uint16_t)~bit;
}

static inline void vram_write16(uint32_t addr, uint16_t value)
{
    addr &= 0xFFFF;
    g_md.vram[addr] = (uint8_t)(value >> 8);
    g_md.vram[addr ^ 1] = (uint8_t)value;
    vdp_update_tile_row(addr);
}

static inline uint16_t cram_read16(uint32_t addr)
{
    return g_md.cram[(addr >> 1) & 0x3F];
}

static inline uint16_t vsram_read16(uint32_t addr)
{
    return g_md.vsram[(addr >> 1) % 40];
}

static void vdp_write_vram_word(uint16_t value)
{
    uint32_t addr = g_md.vdp.addr & 0xFFFF;
    g_md.vram[addr] = (uint8_t)(value >> 8);
    g_md.vram[addr ^ 1] = (uint8_t)value;
    vdp_update_tile_row(addr);
    g_md.vdp.addr += g_md.vdp.regs[15] ? g_md.vdp.regs[15] : 1;
}

static void vdp_data_write(uint16_t value)
{
    MDVDP *vdp = &g_md.vdp;
    int cmd = vdp->code & 0x0F;
    uint32_t inc = vdp->regs[15] ? vdp->regs[15] : 1;

    if (vdp->dma_fill_pending) {
        uint32_t length = ((uint32_t)vdp->regs[20] << 8) | vdp->regs[19];
        uint8_t fill = (uint8_t)(value & 0xFF);

        if (length == 0)
            length = 0x10000;
        vdp_write_vram_word(value);
        for (uint32_t i = 0; i < length; i++) {
            uint32_t addr = vdp->addr & 0xFFFF;
            g_md.vram[addr] = fill;
            vdp_update_tile_row(addr);
            vdp->addr += inc;
        }
        vdp->dma_fill_pending = 0;
        return;
    }

    switch (cmd) {
        case 1:
            vdp_write_vram_word(value);
            break;
        case 3:
            g_md.cram[(vdp->addr >> 1) & 0x3F] = value & 0x0FFF;
            vdp->addr += inc;
            break;
        case 5:
            g_md.vsram[(vdp->addr >> 1) % 40] = value & 0x03FF;
            vdp->addr += inc;
            break;
        default:
            break;
    }
}

void vdp_reset(void)
{
    memset(&g_md.vdp, 0, sizeof(MDVDP));
    memset(g_md.vram, 0, sizeof(g_md.vram));
    memset(vdp_tile_nonzero, 0, sizeof(vdp_tile_nonzero));
    memset(g_md.cram, 0, sizeof(g_md.cram));
    memset(g_md.vsram, 0, sizeof(g_md.vsram));
    g_md.vdp.regs[15] = 2;
}

int vdp_get_width(void)
{
    return (g_md.vdp.regs[12] & 1) ? 320 : 256;
}

int vdp_get_height(void)
{
    return (g_md.vdp.regs[1] & 0x08) ? 240 : 224;
}

uint16_t vdp_read_data(void)
{
    MDVDP *vdp = &g_md.vdp;
    uint16_t value = 0;
    int cmd = vdp->code & 0x0F;
    uint32_t inc = vdp->regs[15] ? vdp->regs[15] : 1;

    switch (cmd) {
        case 0:
            value = vram_read16(vdp->addr);
            vdp->addr += inc;
            break;
        case 4:
            value = vsram_read16(vdp->addr);
            vdp->addr += inc;
            break;
        case 8:
            value = cram_read16(vdp->addr);
            vdp->addr += inc;
            break;
        default:
            break;
    }
    vdp->read_buffer = (uint8_t)value;
    return value;
}

void vdp_write_data(uint16_t value)
{
    vdp_data_write(value);
}

uint16_t vdp_read_ctrl(void)
{
    uint16_t status = 0x3600; // FIFO empty + constant status bits

    if (g_md.vdp.vblank_active || !(g_md.vdp.regs[1] & 0x40))
        status |= 0x0008; // VB: vertical blanking (or display disabled)
    if (g_md.vdp.status & 0x80)
        status |= 0x0080; // VINT pending

    return status;
}

static void vdp_do_dma(void)
{
    MDVDP *vdp = &g_md.vdp;
    uint8_t mode = (vdp->regs[23] >> 6) & 3;
    uint32_t length = ((uint32_t)vdp->regs[20] << 8) | vdp->regs[19];

    if (length == 0)
        length = 0x10000;

    if (mode == 2) {
        vdp->dma_fill_pending = 1;
        return;
    }

    if (mode == 3) {
        uint32_t src = (((uint32_t)vdp->regs[22] << 8) | vdp->regs[21]) & 0xFFFF;
        for (uint32_t i = 0; i < length; i++) {
            uint16_t data = vram_read16(src);
            vdp_data_write(data);
            src = (src + 2) & 0xFFFF;
        }
        return;
    }

    {
        uint32_t src = (((uint32_t)(vdp->regs[23] & 0x7F) << 16) | ((uint32_t)vdp->regs[22] << 8) | vdp->regs[21]) << 1;
        uint32_t high = src & ~0x1FFFFu;

        for (uint32_t i = 0; i < length; i++) {
            uint16_t data = md_read16(src);
            vdp_data_write(data);
            src = high | ((src + 2) & 0x1FFFFu);
        }
    }
}

void vdp_write_ctrl(uint16_t value)
{
    MDVDP *vdp = &g_md.vdp;

    if (vdp->latch) {
        vdp->latch = 0;
        vdp->code |= (uint8_t)((value & 0xF0) >> 2);
        vdp->addr |= ((uint32_t)(value & 0x03) << 14);
        if ((vdp->code & 0x20) && (vdp->regs[1] & 0x10))
            vdp_do_dma();
        return;
    }

    if ((value & 0xC000) == 0x8000) {
        uint8_t reg = (uint8_t)((value >> 8) & 0x1F);
        vdp->regs[reg] = (uint8_t)(value & 0xFF);
        return;
    }

    vdp->latch = 1;
    vdp->code = (uint8_t)((value >> 14) & 3);
    vdp->addr = value & 0x3FFF;
}

static inline uint16_t md_color(uint8_t idx)
{
    uint16_t c = g_md.cram[idx & 0x3F];
    uint32_t r = (c >> 1) & 7;
    uint32_t g = (c >> 5) & 7;
    uint32_t b = (c >> 9) & 7;
    uint32_t r5 = (r << 2) | (r >> 1);
    uint32_t g5 = (g << 2) | (g >> 1);
    uint32_t b5 = (b << 2) | (b >> 1);

    // PS2 GS PSMCT16 (RGBA5551): R bits 0-4, G bits 5-9, B bits 10-14, A bit 15.
    return (uint16_t)(r5 | (g5 << 5) | (b5 << 10) | 0x8000u);
}

void vdp_get_palette(uint16_t *palette)
{
    for (int i = 0; i < 64; i++)
        palette[i] = md_color((uint8_t)i);
}

static inline uint8_t tile_pixel(uint16_t tile, int x, int y, int palette)
{
    uint32_t base = (uint32_t)(tile & 0x7FF) << 5;
    uint8_t byte = g_md.vram[(base + (uint32_t)y * 4 + (uint32_t)(x >> 1)) & 0xFFFF];
    uint8_t pix = (x & 1) ? (byte & 0x0F) : (byte >> 4);
    if (pix == 0)
        return 0;
    return (uint8_t)((palette << 4) | pix);
}

static uint16_t md_pair_idx[4][256];
static uint16_t md_pair_idx_rev[4][256];
static int md_pair_idx_ready;

static void md_init_pair_index(void)
{
    for (int p = 0; p < 4; p++) {
        uint16_t base = (uint16_t)(p << 4);
        for (int b = 0; b < 256; b++) {
            uint8_t hi = (uint8_t)(b >> 4);
            uint8_t lo = (uint8_t)(b & 0x0F);
            uint8_t ohi = hi ? (uint8_t)(base | hi) : 0;
            uint8_t olo = lo ? (uint8_t)(base | lo) : 0;
            md_pair_idx[p][b] = (uint16_t)(ohi | ((uint16_t)olo << 8));
            md_pair_idx_rev[p][b] = (uint16_t)(olo | ((uint16_t)ohi << 8));
        }
    }
    md_pair_idx_ready = 1;
}

static inline void vdp_fill_row(uint8_t *row, int width, uint8_t color)
{
    if ((((uintptr_t)row) & 3u) == 0) {
        uint32_t color4 = (uint32_t)color * 0x01010101u;
        uint32_t *row32 = (uint32_t *)(void *)row;
        int quads = width >> 2;

        for (int x = 0; x < quads; x++)
            row32[x] = color4;
        for (int x = quads << 2; x < width; x++)
            row[x] = color;
    } else {
        for (int x = 0; x < width; x++)
            row[x] = color;
    }
}

static inline void vdp_put_pair(uint8_t *row, int pos, uint16_t colors, int aligned)
{
    uint8_t c0 = (uint8_t)colors;
    uint8_t c1 = (uint8_t)(colors >> 8);

    if (c0 && c1) {
        if (aligned)
            *(uint16_t *)(void *)(row + pos) = colors;
        else {
            row[pos] = c0;
            row[pos + 1] = c1;
        }
    } else {
        if (c0)
            row[pos] = c0;
        if (c1)
            row[pos + 1] = c1;
    }
}

static inline void vdp_put_pair_aligned(uint8_t *row, int pos, uint16_t colors)
{
    uint8_t c0 = (uint8_t)colors;
    uint8_t c1 = (uint8_t)(colors >> 8);

    if (c0 && c1)
        *(uint16_t *)(void *)(row + pos) = colors;
    else {
        if (c0)
            row[pos] = c0;
        if (c1)
            row[pos + 1] = c1;
    }
}

static inline void vdp_put_pair_unaligned(uint8_t *row, int pos, uint16_t colors)
{
    uint8_t c0 = (uint8_t)colors;
    uint8_t c1 = (uint8_t)(colors >> 8);

    if (c0)
        row[pos] = c0;
    if (c1)
        row[pos + 1] = c1;
}

static inline void vdp_put_tile_full(uint8_t *row, int x, uint16_t p0, uint16_t p1, uint16_t p2, uint16_t p3)
{
    if (x & 1) {
        vdp_put_pair_unaligned(row, x, p0);
        vdp_put_pair_unaligned(row, x + 2, p1);
        vdp_put_pair_unaligned(row, x + 4, p2);
        vdp_put_pair_unaligned(row, x + 6, p3);
    } else {
        vdp_put_pair_aligned(row, x, p0);
        vdp_put_pair_aligned(row, x + 2, p1);
        vdp_put_pair_aligned(row, x + 4, p2);
        vdp_put_pair_aligned(row, x + 6, p3);
    }
}

static int vdp_draw_plane_row(uint8_t *row, int x0, int x1, int y, uint32_t base, int cells_w, int cells_h,
                              int hscroll, int fixed_vscroll, int vsram_scroll, int plane, int is_window, int priority)
{
    int mask_x = cells_w - 1;
    int mask_y = cells_h - 1;
    int x = x0;
    int saw_high = 0;
    int have_fixed = is_window || !vsram_scroll;
    int cur_px = 0;
    int cur_tile_x = 0;
    int cur_py = 0;
    uint32_t fixed_base = 0;
    const uint8_t *vram = g_md.vram;

    if (have_fixed) {
        if (is_window) {
            cur_px = x & 7;
            cur_tile_x = (x >> 3) & mask_x;
            cur_py = y & 7;
            fixed_base = base + (uint32_t)(((y >> 3) & mask_y) * cells_w) * 2u;
        } else {
            uint32_t offs = (uint32_t)(x - hscroll);
            int py_total = y + fixed_vscroll;
            cur_px = (int)(offs & 7u);
            cur_tile_x = (int)((offs >> 3) & (uint32_t)mask_x);
            cur_py = py_total & 7;
            fixed_base = base + (uint32_t)(((py_total >> 3) & mask_y) * cells_w) * 2u;
        }
    }

    while (x < x1) {
        int px, py, tile_x, chunk;
        uint32_t addr, tile_row;
        uint16_t entry, tile;
        int palette, hflip, vflip;

        if (have_fixed) {
            px = cur_px;
            py = cur_py;
            tile_x = cur_tile_x;
            chunk = 8 - px;
            addr = (fixed_base + ((uint32_t)tile_x << 1)) & 0xFFFFu;
        } else {
            int vscroll, tile_y;
            uint32_t offs;
            int col = x >> 4;

            vscroll = g_md.vsram[(col * 2 + plane) & 0x3F] & 0x3FF;
            chunk = 16 - (x & 15);
            offs = (uint32_t)(x - hscroll);
            px = (int)(offs & 7u);
            if (chunk > (8 - px))
                chunk = 8 - px;
            tile_x = (int)((offs >> 3) & (uint32_t)mask_x);
            {
                int py_total = y + vscroll;
                tile_y = (py_total >> 3) & mask_y;
                py = py_total & 7;
            }
            addr = (base + (uint32_t)(tile_y * cells_w + tile_x) * 2u) & 0xFFFFu;
        }

        if (chunk > (x1 - x))
            chunk = x1 - x;

        entry = vram_read16(addr);
        if ((int)((entry >> 15) & 1) != priority) {
            if (entry & 0x8000u)
                saw_high = 1;
        } else {
            tile = entry & 0x7FF;
            palette = (entry >> 13) & 3;
            hflip = (entry >> 11) & 1;
            vflip = (entry >> 12) & 1;

            if (vflip)
                py = 7 - py;
            {
                uint32_t row_idx = ((uint32_t)(tile & 0x7FF) << 3) + (uint32_t)py;

                tile_row = row_idx << 2;
                if (!(vdp_tile_nonzero[row_idx >> 4] & (1u << (row_idx & 15u)))) {
                    /* fully transparent tile row: nothing to draw */
                } else if ((chunk == 8) && (px == 0)) {
                    uint8_t b0 = vram[tile_row];
                    uint8_t b1 = vram[tile_row + 1];
                    uint8_t b2 = vram[tile_row + 2];
                    uint8_t b3 = vram[tile_row + 3];
                    const uint16_t *pair = md_pair_idx[palette];
                    const uint16_t *pair_rev = md_pair_idx_rev[palette];
                    uint16_t p0, p1, p2, p3;

                    if (!hflip) {
                        p0 = pair[b0];
                        p1 = pair[b1];
                        p2 = pair[b2];
                        p3 = pair[b3];
                    } else {
                        p0 = pair_rev[b3];
                        p1 = pair_rev[b2];
                        p2 = pair_rev[b1];
                        p3 = pair_rev[b0];
                    }
                    if (!(x & 1)) {
                        uint64_t all = (uint64_t)p0 | ((uint64_t)p1 << 16) | ((uint64_t)p2 << 32) |
                                       ((uint64_t)p3 << 48);

                        if (((all - 0x0101010101010101ULL) & ~all & 0x8080808080808080ULL) == 0) {
                            uint8_t *dst = row + x;
                            *(uint16_t *)(void *)(dst) = p0;
                            *(uint16_t *)(void *)(dst + 2) = p1;
                            *(uint16_t *)(void *)(dst + 4) = p2;
                            *(uint16_t *)(void *)(dst + 6) = p3;
                        } else {
                            vdp_put_tile_full(row, x, p0, p1, p2, p3);
                        }
                    } else {
                        vdp_put_tile_full(row, x, p0, p1, p2, p3);
                    }
                } else {
                    const uint16_t *pair = md_pair_idx[palette];
                    const uint16_t *pair_rev = md_pair_idx_rev[palette];
                    int i = 0;

                    if (!hflip) {
                        if ((px & 1) && (i < chunk)) {
                            uint8_t byte = vram[tile_row + (uint32_t)((px + i) >> 1)];
                            uint8_t color = (uint8_t)(pair[byte] >> 8);
                            if (color)
                                row[x + i] = color;
                            i++;
                        }
                        {
                            int aligned = ((x + i) & 1) == 0;

                            while ((i + 1) < chunk) {
                                int sx = px + i;
                                int pos = x + i;
                                uint8_t byte = vram[tile_row + (uint32_t)(sx >> 1)];
                                vdp_put_pair(row, pos, pair[byte], aligned);
                                i += 2;
                            }
                            if (i < chunk) {
                                int sx = px + i;
                                uint8_t byte = vram[tile_row + (uint32_t)(sx >> 1)];
                                uint8_t color = (uint8_t)pair[byte];
                                if (color)
                                    row[x + i] = color;
                            }
                        }
                    } else {
                        int sx = 7 - px;
                        if (!(sx & 1) && (i < chunk)) {
                            uint8_t byte = vram[tile_row + (uint32_t)(sx >> 1)];
                            uint8_t color = (uint8_t)pair[byte];
                            if (color)
                                row[x + i] = color;
                            i++;
                            sx--;
                        }
                        {
                            int aligned = ((x + i) & 1) == 0;

                            while ((i + 1) < chunk) {
                                int pos = x + i;
                                uint8_t byte = vram[tile_row + (uint32_t)(sx >> 1)];
                                vdp_put_pair(row, pos, pair_rev[byte], aligned);
                                i += 2;
                                sx -= 2;
                            }
                            if (i < chunk) {
                                uint8_t byte = vram[tile_row + (uint32_t)(sx >> 1)];
                                uint8_t color = (uint8_t)(pair[byte] >> 8);
                                if (color)
                                    row[x + i] = color;
                            }
                        }
                    }
                }
            }
        }

        x += chunk;
        if (have_fixed) {
            cur_px = 0;
            cur_tile_x = (cur_tile_x + 1) & mask_x;
        }
    }
    return saw_high;
}

typedef struct
{
    int16_t sy, sx;
    int16_t spr_w, spr_h;
    uint16_t tile_base;
    uint8_t w_cells, h_cells;
    uint8_t hflip, vflip;
    uint8_t pri;
    uint8_t base_color;
} MDSpriteInfo;

static MDSpriteInfo md_sprites[80];

void vdp_render_frame(uint8_t *framebuffer, int stride)
{
    MDVDP *vdp = &g_md.vdp;
    int width = vdp_get_width();
    int height = vdp_get_height();
    int h40 = (width == 320);
    int plane_cells_w = 32;
    int plane_cells_h = 32;
    uint32_t sat_base = (uint32_t)(vdp->regs[5] & 0x7F) << 9;
    uint32_t hscroll_base = (uint32_t)(vdp->regs[13] & 0x7F) << 10;
    uint32_t plane_a_base = (uint32_t)(vdp->regs[2] & 0x38) << 10;
    uint32_t plane_b_base = (uint32_t)(vdp->regs[4] & 0x07) << 13;
    uint32_t window_base = (uint32_t)(vdp->regs[3] & (h40 ? 0x3C : 0x3E)) << 10;
    int win_w = h40 ? 64 : 32;
    int win_x = (vdp->regs[17] & 0x1F) << 4;
    int win_y = (vdp->regs[18] & 0x1F) << 3;
    int win_hdir = (vdp->regs[17] & 0x80) != 0;
    int win_vdir = (vdp->regs[18] & 0x80) != 0;
    int max_sprites = h40 ? 80 : 64;
    int max_line_sprites = h40 ? 20 : 16;
    int hscroll_mode = vdp->regs[11] & 3;
    int vsram_scroll = (vdp->regs[11] & 4) != 0;
    int fixed_vscroll_a = vsram_scroll ? 0 : (g_md.vsram[0] & 0x3FF);
    int fixed_vscroll_b = vsram_scroll ? 0 : (g_md.vsram[1] & 0x3FF);
    uint8_t backdrop = vdp->regs[7] & 0x3F;
    uint8_t sp_buf[MD_SCREEN_MAX_W];
    uint8_t bg = backdrop;

    if (!md_pair_idx_ready)
        md_init_pair_index();

    switch (vdp->regs[16] & 3) {
        case 1:
            plane_cells_w = 64;
            break;
        case 3:
            plane_cells_w = 128;
            break;
        default:
            plane_cells_w = 32;
            break;
    }
    switch ((vdp->regs[16] >> 4) & 3) {
        case 1:
            plane_cells_h = 64;
            break;
        case 3:
            plane_cells_h = 128;
            break;
        default:
            plane_cells_h = 32;
            break;
    }

    uint8_t sprite_count = 0;
    {
        int index = 0;
        int entries_used = 0;

        while ((entries_used < max_sprites) && (index < max_sprites)) {
            uint32_t base = sat_base + (uint32_t)index * 8;
            int sy = (int)(vram_read16(base) & 0x1FF) - 128;
            uint16_t link_size = vram_read16(base + 2);
            int size_field = link_size >> 8;
            int link = link_size & 0x7F;
            uint16_t attr = vram_read16(base + 4);
            int sx = (int)(vram_read16(base + 6) & 0x1FF) - 128;
            int w_cells = ((size_field >> 2) & 3) + 1;
            int h_cells = (size_field & 3) + 1;
            MDSpriteInfo *sp = &md_sprites[sprite_count++];

            sp->sy = (int16_t)sy;
            sp->sx = (int16_t)sx;
            sp->spr_w = (int16_t)(w_cells * 8);
            sp->spr_h = (int16_t)(h_cells * 8);
            sp->tile_base = (uint16_t)(attr & 0x7FF);
            sp->w_cells = (uint8_t)w_cells;
            sp->h_cells = (uint8_t)h_cells;
            sp->hflip = (uint8_t)((attr >> 11) & 1);
            sp->vflip = (uint8_t)((attr >> 12) & 1);
            sp->pri = (uint8_t)((attr & 0x8000) ? 0x80 : 0);
            sp->base_color = (uint8_t)((((attr >> 13) & 3) << 4) | sp->pri);
            entries_used++;
            if (link == 0)
                break;
            index = link;
        }
    }

    if (!(vdp->regs[1] & 0x40)) {
        for (int y = 0; y < height; y++)
            vdp_fill_row(&framebuffer[y * stride], width, bg);
        return;
    }

    for (int y = 0; y < height; y++) {
        uint8_t *row = &framebuffer[y * stride];
        int scroll_line = (hscroll_mode == 3) ? y : ((hscroll_mode == 2) ? (y & ~7) : 0);
        int hscroll_a = vram_read16(hscroll_base + (uint32_t)scroll_line * 4) & 0x3FF;
        int hscroll_b = vram_read16(hscroll_base + (uint32_t)scroll_line * 4 + 2) & 0x3FF;
        int sp_low = 0;
        int sp_high = 0;
        int sp_low_min = width;
        int sp_low_max = -1;
        int sp_high_min = width;
        int sp_high_max = -1;
        int win_v = ((y < win_y) != (win_vdir != 0));
        int wx0 = 0;
        int wx1 = 0;

        vdp_fill_row(row, width, bg);

        memset(sp_buf, 0, (size_t)width);

        {
            int active_sprite_count = 0;

            for (int si = 0; (si < sprite_count) && (active_sprite_count < max_line_sprites); si++) {
                const MDSpriteInfo *sp = &md_sprites[si];
                int sy = sp->sy;
                int spr_h = sp->spr_h;

                if ((y >= sy) && (y < (sy + spr_h)) && (sp->sx < width) && ((sp->sx + sp->spr_w) > 0)) {
                    int sx = sp->sx;
                    int spr_w = sp->spr_w;
                    int w_cells = sp->w_cells;
                    int h_cells = sp->h_cells;
                    int src_y = y - sy;
                    int cell_y, py, c;
                    uint8_t pri = sp->pri;
                    uint8_t base_color = sp->base_color;
                    int clip_x0 = (sx < 0) ? 0 : sx;
                    int clip_x1 = (sx + spr_w > width) ? width : (sx + spr_w);

                    if (sp->vflip)
                        src_y = spr_h - 1 - src_y;

                    if (pri) {
                        if (clip_x0 < sp_high_min)
                            sp_high_min = clip_x0;
                        if (clip_x1 - 1 > sp_high_max)
                            sp_high_max = clip_x1 - 1;
                    } else {
                        if (clip_x0 < sp_low_min)
                            sp_low_min = clip_x0;
                        if (clip_x1 - 1 > sp_low_max)
                            sp_low_max = clip_x1 - 1;
                    }

                    cell_y = src_y >> 3;
                    py = src_y & 7;
                    active_sprite_count++;

                    for (c = 0; c < w_cells; c++) {
                        int dest_base = sx + c * 8;
                        int src_cell = sp->hflip ? (w_cells - 1 - c) : c;
                        uint16_t tile = (uint16_t)(sp->tile_base + src_cell * h_cells + cell_y);
                        uint32_t tile_row = ((uint32_t)(tile & 0x7FF) << 5) + (uint32_t)py * 4u;
                        int p0 = 0;
                        int p1 = 8;
                        int p;

                        if (dest_base < 0)
                            p0 = -dest_base;
                        if (dest_base + 8 > width)
                            p1 = width - dest_base;
                        if (p1 > 8)
                            p1 = 8;

                        for (p = p0; p < p1; p++) {
                            int sx_pos = dest_base + p;
                            int src_p = sp->hflip ? (7 - p) : p;
                            uint8_t byte, pix;

                            if (sp_buf[sx_pos] != 0)
                                continue;
                            byte = g_md.vram[tile_row + (uint32_t)(src_p >> 1)];
                            pix = (src_p & 1) ? (uint8_t)(byte & 0x0F) : (uint8_t)(byte >> 4);
                            if (pix != 0) {
                                sp_buf[sx_pos] = base_color | pix;
                                if (pri)
                                    sp_high = 1;
                                else
                                    sp_low = 1;
                            }
                        }
                    }
                }
            }
        }

        if (!win_v) {
            if (!win_hdir) {
                wx0 = 0;
                wx1 = win_x;
            } else {
                wx0 = win_x;
                wx1 = width;
            }
            if (wx0 < 0)
                wx0 = 0;
            if (wx1 > width)
                wx1 = width;
        }

        {
            int high_b = 0;
            int high_a = 0;

            for (int pass = 0; pass < 2; pass++) {
                int need_sprites = (pass == 0) ? sp_low : sp_high;

                if ((pass == 1) && !high_b && !high_a && !need_sprites)
                    break;

                if ((pass == 0) || high_b) {
                    int hb = vdp_draw_plane_row(row, 0, width, y, plane_b_base, plane_cells_w, plane_cells_h, hscroll_b,
                                                fixed_vscroll_b, vsram_scroll, 1, 0, pass);
                    if (pass == 0)
                        high_b = hb;
                }

                if ((pass == 0) || high_a) {
                    int ha = 0;

                    if (win_v) {
                        ha = vdp_draw_plane_row(row, 0, width, y, window_base, win_w, plane_cells_h, 0, 0, 0, 0, 1,
                                                pass);
                    } else if (wx1 > wx0) {
                        if (wx0 > 0)
                            ha |= vdp_draw_plane_row(row, 0, wx0, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                     hscroll_a, fixed_vscroll_a, vsram_scroll, 0, 0, pass);
                        ha |= vdp_draw_plane_row(row, wx0, wx1, y, window_base, win_w, plane_cells_h, 0, 0, 0, 0, 1,
                                                 pass);
                        if (wx1 < width)
                            ha |= vdp_draw_plane_row(row, wx1, width, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                     hscroll_a, fixed_vscroll_a, vsram_scroll, 0, 0, pass);
                    } else {
                        ha = vdp_draw_plane_row(row, 0, width, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                hscroll_a, fixed_vscroll_a, vsram_scroll, 0, 0, pass);
                    }

                    if (pass == 0)
                        high_a = ha;
                }

                if (need_sprites) {
                    int sx0 = (pass == 0) ? sp_low_min : sp_high_min;
                    int sx1 = (pass == 0) ? sp_low_max : sp_high_max;

                    for (int x = sx0; x <= sx1; x++) {
                        uint8_t v = sp_buf[x];
                        if (v && ((int)(v >> 7) == pass))
                            row[x] = v & 0x3F;
                    }
                }
            }
        }
    }
}

static uint8_t controller_read(int port)
{
    uint16_t pad = (port == 0) ? g_md.pad1 : g_md.pad2;
    int th = (g_md.io_ctrl[port] & 0x40) ? ((g_md.io_data[port] & 0x40) != 0) : 1;
    int phase = g_md.pad_th_phase[port];
    uint8_t res = (uint8_t)(0x80 | (th ? 0x40 : 0x00));

    if (phase == 2 && !th) {
        /* 6-button pad: second TH-low read returns A/Start with low nibble 0. */
        uint8_t data = 0x30;
        if (pad & (1u << 4))
            data &= (uint8_t)~0x10; /* A */
        if (pad & (1u << 7))
            data &= (uint8_t)~0x20; /* Start */
        return (uint8_t)(res | data);
    }

    if (phase == 3) {
        if (th) {
            /* ?1CB MXYZ (D0=Z, D1=Y, D2=X, D3=Mode), active low. */
            uint8_t data = 0x3F;
            if (pad & (1u << 5))
                data &= (uint8_t)~0x10; /* B */
            if (pad & (1u << 6))
                data &= (uint8_t)~0x20; /* C */
            if (pad & (1u << 10))
                data &= (uint8_t)~0x01; /* Z */
            if (pad & (1u << 9))
                data &= (uint8_t)~0x02; /* Y */
            if (pad & (1u << 8))
                data &= (uint8_t)~0x04; /* X */
            if (pad & (1u << 11))
                data &= (uint8_t)~0x08; /* Mode */
            return (uint8_t)(res | data);
        } else {
            /* ?0SA 1111 */
            uint8_t data = 0x1F;
            if (pad & (1u << 4))
                data &= (uint8_t)~0x10; /* A */
            if (pad & (1u << 7))
                data &= (uint8_t)~0x20; /* Start */
            return (uint8_t)(res | data);
        }
    }

    if (th) {
        /* ?1CB RLDU */
        uint8_t data = 0x3F;
        if (pad & (1u << 0))
            data &= (uint8_t)~0x01; /* Up */
        if (pad & (1u << 1))
            data &= (uint8_t)~0x02; /* Down */
        if (pad & (1u << 2))
            data &= (uint8_t)~0x04; /* Left */
        if (pad & (1u << 3))
            data &= (uint8_t)~0x08; /* Right */
        if (pad & (1u << 5))
            data &= (uint8_t)~0x10; /* B */
        if (pad & (1u << 6))
            data &= (uint8_t)~0x20; /* C */
        return (uint8_t)(res | data);
    }

    /* ?0SA 00DU */
    {
        uint8_t data = 0x33;
        if (pad & (1u << 0))
            data &= (uint8_t)~0x01; /* Up */
        if (pad & (1u << 1))
            data &= (uint8_t)~0x02; /* Down */
        if (pad & (1u << 4))
            data &= (uint8_t)~0x10; /* A */
        if (pad & (1u << 7))
            data &= (uint8_t)~0x20; /* Start */
        return (uint8_t)(res | data);
    }
}

static uint8_t io_read8(uint32_t address)
{
    switch (address & 0xFF) {
        case 0x01:
            return 0xA0; // Export, NTSC
        case 0x03:
            return controller_read(0);
        case 0x05:
            return controller_read(1);
        case 0x07:
            return 0xFF;
        case 0x09:
            return g_md.io_ctrl[0];
        case 0x0B:
            return g_md.io_ctrl[1];
        case 0x0D:
            return g_md.io_ctrl[2];
        default:
            return 0xFF;
    }
}

static void io_data_write(int port, uint8_t value)
{
    uint8_t old = g_md.io_data[port];
    uint32_t now = g_md.io_cycle_base + (uint32_t)g_md.cpu.cycles;

    if ((int32_t)(now - g_md.pad_last_write[port]) > (25 * 488))
        g_md.pad_th_phase[port] = 0;
    g_md.pad_last_write[port] = now;

    if (!(old & 0x40) && (value & 0x40))
        g_md.pad_th_phase[port]++;
    g_md.io_data[port] = value;
}

static void io_write8(uint32_t address, uint8_t value)
{
    switch (address & 0xFF) {
        case 0x03:
            io_data_write(0, value);
            break;
        case 0x05:
            io_data_write(1, value);
            break;
        case 0x07:
            g_md.io_data[2] = value;
            break;
        case 0x09:
            g_md.io_ctrl[0] = value;
            break;
        case 0x0B:
            g_md.io_ctrl[1] = value;
            break;
        case 0x0D:
            g_md.io_ctrl[2] = value;
            break;
        default:
            break;
    }
}

static uint32_t rom_index(uint32_t addr)
{
    if (g_md.rom_size == 0)
        return 0;
    if (g_md.rom_mask)
        return addr & g_md.rom_mask;
    return addr % g_md.rom_size;
}

uint8_t md_read8(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr < 0x400000) {
        if (g_md.rom != NULL)
            return g_md.rom[rom_index(addr)];
        return 0;
    }
    if (addr >= 0xE00000)
        return g_md.ram[addr & 0xFFFF];
    if ((addr >= 0xA00000) && (addr < 0xA10000)) {
        if ((addr & 0x4000) == 0)
            return g_md.zram[addr & 0x1FFF];
        if ((addr & 0x6000) == 0x4000)
            return md_ym2612_read_port((uint8_t)(addr & 3));
        if ((addr & 0x7FF9) == 0x7F11)
            return 0xFF; // PSG
        return 0x00;
    }
    if ((addr >= 0xA10000) && (addr < 0xA10020))
        return io_read8(addr);
    if ((addr >= 0xA11100) && (addr < 0xA11300)) {
        /* BUSREQ: bit0/bit8 = 1 while Z80 still owns the bus, 0 when 68k owns it. */
        if ((addr & 0xFFFFFFFE) == 0xA11100)
            return (g_md.z80_bus_req ? 0x00 : 0x01);
        return 0;
    }
    if ((addr >= 0xC00000) && (addr < 0xC00020)) {
        uint32_t a = addr & 0x1C;
        int odd = (int)(addr & 1);
        if (a == 0x00) {
            uint16_t data = vdp_read_data();
            return odd ? (uint8_t)(data & 0xFF) : (uint8_t)(data >> 8);
        }
        if (a == 0x04) {
            uint16_t status = vdp_read_ctrl();
            return odd ? (uint8_t)(status & 0xFF) : (uint8_t)(status >> 8);
        }
        if (a >= 0x08)
            return odd ? 0x00 : (uint8_t)(g_md.vdp.scanline & 0xFF);
        return 0;
    }
    return g_md.last_io_value;
}

uint16_t md_read16(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;
    uint8_t hi, lo;

    if (addr < 0x400000) {
        if (g_md.rom == NULL)
            return 0;
        {
            uint32_t idx = rom_index(addr);
            uint8_t hi8 = g_md.rom[idx];
            uint8_t lo8 = g_md.rom[rom_index(addr + 1)];
            return (uint16_t)(((uint16_t)hi8 << 8) | lo8);
        }
    }
    if (addr >= 0xE00000) {
        uint32_t off = addr & 0xFFFF;
        return (uint16_t)(((uint16_t)g_md.ram[off] << 8) | g_md.ram[(off + 1) & 0xFFFF]);
    }
    if ((addr >= 0xC00000) && (addr < 0xC00020)) {
        uint32_t a = addr & 0x1C;
        if (a == 0x00)
            return vdp_read_data();
        if (a == 0x04)
            return vdp_read_ctrl();
        if (a == 0x08)
            return (uint16_t)((g_md.vdp.scanline << 8) | 0x00);
        return 0;
    }
    if ((addr >= 0xA11100) && (addr < 0xA11300)) {
        if ((addr & 0xFFFFFFFE) == 0xA11100)
            return g_md.z80_bus_req ? 0x0000 : 0x0100;
        return 0;
    }

    hi = md_read8(addr);
    lo = md_read8(addr + 1);
    return (uint16_t)(((uint16_t)hi << 8) | lo);
}

uint32_t md_read32(uint32_t address)
{
    uint32_t hi = md_read16(address);
    uint32_t lo = md_read16(address + 2);
    return (hi << 16) | lo;
}

void md_write8(uint32_t address, uint8_t value)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr >= 0xE00000) {
        g_md.ram[addr & 0xFFFF] = value;
        return;
    }
    if (((addr >= 0xC00000) && (addr < 0xC00020)) && ((addr & 0xF9) == 0x11)) {
        md_psg_write(value);
        return;
    }
    if ((addr >= 0xA00000) && (addr < 0xA10000)) {
        if ((addr & 0x4000) == 0)
            g_md.zram[addr & 0x1FFF] = value;
        else if ((addr & 0x6000) == 0x4000)
            md_ym2612_write_port((uint8_t)(addr & 3), value);
        else if ((addr & 0x7F00) == 0x6000)
            g_md.z80_bank = (uint16_t)(((g_md.z80_bank >> 1) | ((value & 1) << 8)) & 0x1FF);
        else if ((addr & 0x7FF9) == 0x7F11)
            md_psg_write(value);
        return;
    }
    if ((addr >= 0xA10000) && (addr < 0xA10020)) {
        io_write8(addr, value);
        return;
    }
    if ((addr >= 0xA11100) && (addr < 0xA11300)) {
        if ((addr & 0xFFFFFFFE) == 0xA11100) {
            g_md.z80_bus_req = (value & 1) ? 1 : 0;
            if ((value & 1) == 0) {
                g_md.z80_bus_released = 1;
                md_sound_z80_early();
            }
        } else if ((addr & 0xFFFFFFFE) == 0xA11200) {
            uint8_t r = (value & 1) ? 1 : 0;
            if (!r && g_md.z80_reset)
                md_sound_z80_reset();
            g_md.z80_reset = r;
        }
        return;
    }
    if ((addr >= 0xC00000) && (addr < 0xC00020)) {
        uint32_t a = addr & 0x1C;
        if (a == 0x00)
            vdp_write_data(value);
        else if (a == 0x04)
            vdp_write_ctrl(value);
        return;
    }
    g_md.last_io_value = value;
}

void md_write16(uint32_t address, uint16_t value)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr >= 0xE00000) {
        uint32_t off = addr & 0xFFFF;
        g_md.ram[off] = (uint8_t)(value >> 8);
        g_md.ram[(off + 1) & 0xFFFF] = (uint8_t)value;
        return;
    }
    if ((addr >= 0xC00000) && (addr < 0xC00020)) {
        if ((addr & 0xF9) == 0x10) {
            md_psg_write((uint8_t)value);
            return;
        }
        if ((addr & 0xF9) == 0x11) {
            md_psg_write((uint8_t)(value >> 8));
            return;
        }
        {
            uint32_t a = addr & 0x1C;
            if (a == 0x00)
                vdp_write_data(value);
            else if (a == 0x04)
                vdp_write_ctrl(value);
        }
        return;
    }
    if ((addr >= 0xA11100) && (addr < 0xA11300)) {
        if ((addr & 0xFFFFFFFE) == 0xA11100) {
            g_md.z80_bus_req = (value & 0x100) ? 1 : 0;
            if ((value & 0x100) == 0) {
                g_md.z80_bus_released = 1;
                md_sound_z80_early();
            }
        } else if ((addr & 0xFFFFFFFE) == 0xA11200) {
            uint8_t r = (value & 0x100) ? 1 : 0;
            if (!r && g_md.z80_reset)
                md_sound_z80_reset();
            g_md.z80_reset = r;
        }
        return;
    }
    if ((addr >= 0xA00000) && (addr < 0xA10000)) {
        md_write8(addr, (uint8_t)(value >> 8));
        return;
    }
    if ((addr >= 0xA10000) && (addr < 0xA10020)) {
        io_write8(addr, (uint8_t)(value >> 8));
        io_write8(addr + 1, (uint8_t)value);
        return;
    }

    md_write8(addr, (uint8_t)(value >> 8));
    md_write8(addr + 1, (uint8_t)value);
}

void md_write32(uint32_t address, uint32_t value)
{
    md_write16(address, (uint16_t)(value >> 16));
    md_write16(address + 2, (uint16_t)value);
}

void md_machine_reset(void)
{
    memset(g_md.ram, 0, sizeof(g_md.ram));
    memset(g_md.zram, 0, sizeof(g_md.zram));
    memset(g_md.io_data, 0, sizeof(g_md.io_data));
    memset(g_md.io_ctrl, 0, sizeof(g_md.io_ctrl));
    g_md.io_data[0] = 0x40;
    g_md.io_data[1] = 0x40;
    g_md.io_data[2] = 0x40;
    g_md.z80_bus_req = 0;
    g_md.z80_bus_released = 0;
    g_md.z80_reset = 0;
    g_md.z80_bank = 0;
    g_md.pad1 = 0;
    g_md.pad2 = 0;
    g_md.pad_th_phase[0] = 0;
    g_md.pad_th_phase[1] = 0;
    g_md.pad_last_write[0] = 0;
    g_md.pad_last_write[1] = 0;
    g_md.frame_cycle = 0;
    g_md.io_cycle_base = 0;
    g_md.last_io_value = 0;
    vdp_reset();
    m68k_reset();
    md_sound_reset();
}

void md_run_frame(uint8_t *framebuffer, int stride)
{
    MDVDP *vdp = &g_md.vdp;

    md_sound_begin_frame();
    vdp->vblank_active = 0;
    vdp->status &= ~0x80;
    g_md.io_cycle_base = g_md.frame_cycle;
    m68k_run(104000);

    vdp->vblank_active = 1;
    vdp->status |= 0x80;
    if (vdp->regs[1] & 0x20)
        m68k_set_irq(6);
    g_md.io_cycle_base = g_md.frame_cycle + 104000;
    m68k_run(24000);
    g_md.frame_cycle += 128000;

    vdp_render_frame(framebuffer, stride);

    vdp->vblank_active = 0;
    vdp->status &= ~0x80;
    g_md.cpu.pending_irq = 0;
}
