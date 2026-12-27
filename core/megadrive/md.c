#include "md.h"

#include <string.h>

MDState g_md;

static inline uint16_t vram_read16(uint32_t addr)
{
    addr &= 0xFFFF;
    return ((uint16_t)g_md.vram[addr] << 8) | g_md.vram[(addr + 1) & 0xFFFF];
}

static inline void vram_write16(uint32_t addr, uint16_t value)
{
    addr &= 0xFFFF;
    g_md.vram[addr] = (uint8_t)(value >> 8);
    g_md.vram[addr ^ 1] = (uint8_t)value;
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
            g_md.vram[vdp->addr & 0xFFFF] = fill;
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

static inline uint8_t tile_pixel(uint16_t tile, int x, int y, int palette)
{
    uint32_t base = (uint32_t)(tile & 0x7FF) << 5;
    uint8_t byte = g_md.vram[(base + (uint32_t)y * 4 + (uint32_t)(x >> 1)) & 0xFFFF];
    uint8_t pix = (x & 1) ? (byte & 0x0F) : (byte >> 4);
    if (pix == 0)
        return 0;
    return (uint8_t)((palette << 4) | pix);
}

static uint32_t md_pair_clr[4][256];
static uint32_t md_pair_clr_rev[4][256];

static void md_init_pair_colors(const uint16_t *pal)
{
    for (int p = 0; p < 4; p++) {
        uint16_t base = (uint16_t)(p << 4);
        for (int b = 0; b < 256; b++) {
            uint8_t hi = (uint8_t)(b >> 4);
            uint8_t lo = (uint8_t)(b & 0x0F);
            uint16_t chi = hi ? pal[base | hi] : 0;
            uint16_t clo = lo ? pal[base | lo] : 0;
            md_pair_clr[p][b] = (uint32_t)chi | ((uint32_t)clo << 16);
            md_pair_clr_rev[p][b] = (uint32_t)clo | ((uint32_t)chi << 16);
        }
    }
}

static void vdp_draw_plane_row(uint16_t *row, int x0, int x1, int y, uint32_t base, int cells_w, int cells_h,
                               int hscroll, int fixed_vscroll, int vsram_scroll, int plane, int is_window, int priority)
{
    int mask_x = cells_w - 1;
    int mask_y = cells_h - 1;
    int x = x0;

    while (x < x1) {
        int vscroll = fixed_vscroll;
        int px, py, tile_x, tile_y, chunk;
        uint32_t offs, addr, tile_row;
        uint16_t entry, tile;
        int palette, hflip, vflip;

        if (is_window) {
            px = x & 7;
            tile_x = (x >> 3) & mask_x;
            tile_y = (y >> 3) & mask_y;
            py = y & 7;
            chunk = 8 - px;
        } else {
            if (vsram_scroll) {
                int col = x >> 4;
                vscroll = g_md.vsram[(col * 2 + plane) & 0x3F] & 0x3FF;
                chunk = 16 - (x & 15);
            } else {
                chunk = 8;
            }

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
        }

        if (chunk > (x1 - x))
            chunk = x1 - x;

        addr = (base + (uint32_t)(tile_y * cells_w + tile_x) * 2u) & 0xFFFFu;
        entry = vram_read16(addr);
        if ((int)((entry >> 15) & 1) != priority) {
            x += chunk;
            continue;
        }

        tile = entry & 0x7FF;
        palette = (entry >> 13) & 3;
        hflip = (entry >> 11) & 1;
        vflip = (entry >> 12) & 1;

        if (vflip)
            py = 7 - py;
        tile_row = ((uint32_t)(tile & 0x7FF) << 5) + (uint32_t)py * 4u;
        {
            int i = 0;

            if (!hflip) {
                if ((px & 1) && (i < chunk)) {
                    uint8_t byte = g_md.vram[tile_row + (uint32_t)((px + i) >> 1)];
                    uint16_t color = (uint16_t)(md_pair_clr[palette][byte] >> 16);
                    if (color)
                        row[x + i] = color;
                    i++;
                }
                while ((i + 1) < chunk) {
                    int sx = px + i;
                    uint8_t byte = g_md.vram[tile_row + (uint32_t)(sx >> 1)];
                    uint32_t colors = md_pair_clr[palette][byte];
                    uint16_t c0 = (uint16_t)colors;
                    uint16_t c1 = (uint16_t)(colors >> 16);
                    if (c0)
                        row[x + i] = c0;
                    if (c1)
                        row[x + i + 1] = c1;
                    i += 2;
                }
                if (i < chunk) {
                    int sx = px + i;
                    uint8_t byte = g_md.vram[tile_row + (uint32_t)(sx >> 1)];
                    uint16_t color = (uint16_t)md_pair_clr[palette][byte];
                    if (color)
                        row[x + i] = color;
                }
            } else {
                int sx = 7 - px;
                if (!(sx & 1) && (i < chunk)) {
                    uint8_t byte = g_md.vram[tile_row + (uint32_t)(sx >> 1)];
                    uint16_t color = (uint16_t)md_pair_clr[palette][byte];
                    if (color)
                        row[x + i] = color;
                    i++;
                    sx--;
                }
                while ((i + 1) < chunk) {
                    uint8_t byte = g_md.vram[tile_row + (uint32_t)(sx >> 1)];
                    uint32_t colors = md_pair_clr_rev[palette][byte];
                    uint16_t c0 = (uint16_t)colors;
                    uint16_t c1 = (uint16_t)(colors >> 16);
                    if (c0)
                        row[x + i] = c0;
                    if (c1)
                        row[x + i + 1] = c1;
                    i += 2;
                    sx -= 2;
                }
                if (i < chunk) {
                    uint8_t byte = g_md.vram[tile_row + (uint32_t)(sx >> 1)];
                    uint16_t color = (uint16_t)(md_pair_clr[palette][byte] >> 16);
                    if (color)
                        row[x + i] = color;
                }
            }
        }

        x += chunk;
    }
}

void vdp_render_frame(uint16_t *framebuffer, int stride)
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
    uint16_t pal[64];
    uint16_t bg;

    for (int i = 0; i < 64; i++)
        pal[i] = md_color((uint8_t)i);
    md_init_pair_colors(pal);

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

    bg = pal[backdrop];
    if (!(vdp->regs[1] & 0x40)) {
        for (int y = 0; y < height; y++) {
            uint16_t *row = &framebuffer[y * stride];
            for (int x = 0; x < width; x++)
                row[x] = bg;
        }
        return;
    }

    for (int y = 0; y < height; y++) {
        uint16_t *row = &framebuffer[y * stride];
        int scroll_line = (hscroll_mode == 3) ? y : ((hscroll_mode == 2) ? (y & ~7) : 0);
        int hscroll_a = vram_read16(hscroll_base + (uint32_t)scroll_line * 4) & 0x3FF;
        int hscroll_b = vram_read16(hscroll_base + (uint32_t)scroll_line * 4 + 2) & 0x3FF;
        int sp_low = 0;
        int sp_high = 0;
        int win_v = ((y < win_y) != (win_vdir != 0));
        int wx0 = 0;
        int wx1 = 0;

        for (int x = 0; x < width; x++)
            row[x] = bg;

        memset(sp_buf, 0, (size_t)width);

        {
            int index = 0;
            int entries_used = 0;
            int active_sprite_count = 0;

            while ((entries_used < max_sprites) && (index < max_sprites) && (active_sprite_count < max_line_sprites)) {
                uint32_t base = sat_base + (uint32_t)index * 8;
                int sy = (int)(vram_read16(base) & 0x1FF) - 128;
                uint16_t link_size = vram_read16(base + 2);
                int size_field = link_size >> 8;
                int link = link_size & 0x7F;
                uint16_t attr = vram_read16(base + 4);
                int sx = (int)(vram_read16(base + 6) & 0x1FF) - 128;
                int w_cells = ((size_field >> 2) & 3) + 1;
                int h_cells = (size_field & 3) + 1;
                int spr_w = w_cells * 8;
                int spr_h = h_cells * 8;

                entries_used++;

                if ((y >= sy) && (y < (sy + spr_h)) && (sx < width) && ((sx + spr_w) > 0)) {
                    int src_y = y - sy;
                    int cell_y, py;
                    int palette = (attr >> 13) & 3;
                    int hflip = (attr & 0x0800) != 0;
                    uint8_t pri = (attr & 0x8000) ? 0x80 : 0;

                    if (attr & 0x1000)
                        src_y = spr_h - 1 - src_y;

                    cell_y = src_y >> 3;
                    py = src_y & 7;
                    active_sprite_count++;

                    for (int x = 0; x < spr_w; x++) {
                        int sx_pos = sx + x;
                        int src_x, cell_x;
                        uint16_t tile;
                        uint8_t pix;

                        if ((unsigned)sx_pos >= (unsigned)width)
                            continue;
                        if (sp_buf[sx_pos] != 0)
                            continue;

                        src_x = hflip ? (spr_w - 1 - x) : x;
                        cell_x = src_x >> 3;
                        tile = (uint16_t)((attr & 0x7FF) + cell_x * h_cells + cell_y);
                        pix = tile_pixel(tile, src_x & 7, py, palette);
                        if (pix != 0) {
                            sp_buf[sx_pos] = pix | pri;
                            if (pri)
                                sp_high = 1;
                            else
                                sp_low = 1;
                        }
                    }
                }

                if (link == 0)
                    break;
                index = link;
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

        for (int pass = 0; pass < 2; pass++) {
            vdp_draw_plane_row(row, 0, width, y, plane_b_base, plane_cells_w, plane_cells_h, hscroll_b,
                               fixed_vscroll_b, vsram_scroll, 1, 0, pass);

            if (win_v) {
                vdp_draw_plane_row(row, 0, width, y, window_base, win_w, plane_cells_h, 0, 0, 0, 0, 1, pass);
            } else if (wx1 > wx0) {
                if (wx0 > 0)
                    vdp_draw_plane_row(row, 0, wx0, y, plane_a_base, plane_cells_w, plane_cells_h, hscroll_a,
                                       fixed_vscroll_a, vsram_scroll, 0, 0, pass);
                vdp_draw_plane_row(row, wx0, wx1, y, window_base, win_w, plane_cells_h, 0, 0, 0, 0, 1, pass);
                if (wx1 < width)
                    vdp_draw_plane_row(row, wx1, width, y, plane_a_base, plane_cells_w, plane_cells_h, hscroll_a,
                                       fixed_vscroll_a, vsram_scroll, 0, 0, pass);
            } else {
                vdp_draw_plane_row(row, 0, width, y, plane_a_base, plane_cells_w, plane_cells_h, hscroll_a,
                                   fixed_vscroll_a, vsram_scroll, 0, 0, pass);
            }

            if ((pass == 0) ? sp_low : sp_high) {
                for (int x = 0; x < width; x++) {
                    uint8_t v = sp_buf[x];
                    if (v && ((int)(v >> 7) == pass))
                        row[x] = pal[v & 0x3F];
                }
            }
        }
    }
}

static uint8_t controller_read(int port)
{
    uint16_t pad = (port == 0) ? g_md.pad1 : g_md.pad2;
    int th = (g_md.io_ctrl[port] & 0x40) ? ((g_md.io_data[port] & 0x40) != 0) : 1;
    uint8_t res = (uint8_t)(0x80 | (th ? 0x40 : 0x00) | 0x3F);

    if (th) {
        if (pad & (1 << 0))
            res &= ~0x01; // Up
        if (pad & (1 << 1))
            res &= ~0x02; // Down
        if (pad & (1 << 2))
            res &= ~0x04; // Left
        if (pad & (1 << 3))
            res &= ~0x08; // Right
        if (pad & (1 << 5))
            res &= ~0x10; // B
        if (pad & (1 << 6))
            res &= ~0x20; // C
    } else {
        if (pad & (1 << 4))
            res &= ~0x10; // A
        if (pad & (1 << 7))
            res &= ~0x20; // Start
    }

    return res;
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

static void io_write8(uint32_t address, uint8_t value)
{
    switch (address & 0xFF) {
        case 0x03:
            g_md.io_data[0] = value;
            break;
        case 0x05:
            g_md.io_data[1] = value;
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
            return 0x00; // YM2612: status not busy
        if ((addr & 0x7FF9) == 0x7F11)
            return 0x00; // PSG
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
    if ((addr >= 0xA00000) && (addr < 0xA10000)) {
        if ((addr & 0x4000) == 0)
            g_md.zram[addr & 0x1FFF] = value;
        return;
    }
    if ((addr >= 0xA10000) && (addr < 0xA10020)) {
        io_write8(addr, value);
        return;
    }
    if ((addr >= 0xA11100) && (addr < 0xA11300)) {
        if ((addr & 0xFFFFFFFE) == 0xA11100)
            g_md.z80_bus_req = (value & 1) ? 1 : 0;
        else if ((addr & 0xFFFFFFFE) == 0xA11200)
            g_md.z80_reset = (value & 1) ? 1 : 0;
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
        uint32_t a = addr & 0x1C;
        if (a == 0x00)
            vdp_write_data(value);
        else if (a == 0x04)
            vdp_write_ctrl(value);
        return;
    }
    if ((addr >= 0xA11100) && (addr < 0xA11300)) {
        if ((addr & 0xFFFFFFFE) == 0xA11100)
            g_md.z80_bus_req = (value & 0x100) ? 1 : 0;
        else if ((addr & 0xFFFFFFFE) == 0xA11200)
            g_md.z80_reset = (value & 0x100) ? 1 : 0;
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
    g_md.z80_reset = 0;
    g_md.pad1 = 0;
    g_md.pad2 = 0;
    g_md.last_io_value = 0;
    vdp_reset();
    m68k_reset();
}

void md_run_frame(uint16_t *framebuffer, int stride)
{
    MDVDP *vdp = &g_md.vdp;

    vdp->vblank_active = 0;
    vdp->status &= ~0x80;
    m68k_run(104000);

    vdp->vblank_active = 1;
    vdp->status |= 0x80;
    if (vdp->regs[1] & 0x20)
        m68k_set_irq(6);
    m68k_run(24000);

    vdp_render_frame(framebuffer, stride);

    vdp->vblank_active = 0;
    vdp->status &= ~0x80;
    g_md.cpu.pending_irq = 0;
}
