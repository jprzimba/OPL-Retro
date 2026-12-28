#include "md.h"
#include "md_sound.h"

#include <string.h>

MDState g_md;

static uint8_t *md_inline_fb;
static int md_inline_stride;
static int md_inline_pending_start = -1;
static int md_inline_pending_end = -1;
static void md_inline_flush_pending(void);

static inline uint16_t vram_read16(uint32_t addr)
{
    addr &= 0xFFFF;
    return ((uint16_t)g_md.vram[addr] << 8) | g_md.vram[(addr + 1) & 0xFFFF];
}

/* One bit per 4-byte VRAM tile row: 1 when the row contains any visible pixel. */
static uint16_t vdp_tile_nonzero[1024];
static uint16_t vdp_tile_opaque[1024];
static int vdp_panel_sp_reset = 1;
static uint8_t md_panel_sp[8][MD_SCREEN_MAX_W];
static int md_panel_sp_min[8];
static int md_panel_sp_max[8];
static uint32_t md_sat_write_epoch;
static uint32_t md_sprite_cache_epoch;
static uint32_t md_sprite_cache_sat_base;
static uint8_t md_sprite_cache_reg12;
static uint8_t md_sprite_cache_field;
static int md_sprite_cache_max;
static int md_sprite_cache_count;
static int md_sprite_cache_valid;

static inline void vdp_update_tile_row(uint32_t addr)
{
    uint32_t row = (addr & 0xFFFFu) >> 2;
    uint32_t base = row << 2;
    uint32_t sat_base = (uint32_t)(g_md.vdp.regs[5] & 0x7F) << 9;

    if (((base - sat_base) & 0xFFFFu) < 640u)
        md_sat_write_epoch++;
    uint16_t bit = (uint16_t)(1u << (row & 15u));
    uint16_t *word = &vdp_tile_nonzero[row >> 4];
    uint16_t *opaque = &vdp_tile_opaque[row >> 4];
    uint8_t b0 = g_md.vram[base];
    uint8_t b1 = g_md.vram[base + 1];
    uint8_t b2 = g_md.vram[base + 2];
    uint8_t b3 = g_md.vram[base + 3];
    uint8_t any = (uint8_t)(b0 | b1 | b2 | b3);

    if (any)
        *word |= bit;
    else
        *word &= (uint16_t)~bit;
    if ((b0 & 0x0Fu) && (b0 & 0xF0u) && (b1 & 0x0Fu) && (b1 & 0xF0u) && (b2 & 0x0Fu) && (b2 & 0xF0u) &&
        (b3 & 0x0Fu) && (b3 & 0xF0u))
        *opaque |= bit;
    else
        *opaque &= (uint16_t)~bit;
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

    if ((md_inline_pending_start >= 0) && (md_inline_fb != NULL))
        md_inline_flush_pending();
    int cmd = vdp->code & 0x0F;
    uint32_t inc = vdp->regs[15] ? vdp->regs[15] : 1;

    if (vdp->dma_fill_pending) {
        uint32_t length = ((uint32_t)vdp->regs[20] << 8) | vdp->regs[19];
        uint8_t fill = (uint8_t)(value & 0xFF);

        if (length == 0)
            length = 0x10000;
        vdp_write_vram_word(value);
        if ((inc == 1u) || (inc == 2u)) {
            uint32_t first = vdp->addr & 0xFFFFu;
            uint32_t addr = first;
            uint32_t last = (first + (inc * (length - 1u))) & 0xFFFFu;
            uint32_t r, r_end;

            for (uint32_t i = 0; i < length; i++) {
                g_md.vram[addr] = fill;
                addr = (addr + inc) & 0xFFFFu;
            }
            vdp->addr += inc * length;
            r = first >> 2;
            r_end = last >> 2;
            if (r <= r_end) {
                for (; r <= r_end; r++)
                    vdp_update_tile_row(r << 2);
            } else {
                for (; r < 0x4000u; r++)
                    vdp_update_tile_row(r << 2);
                for (r = 0; r <= r_end; r++)
                    vdp_update_tile_row(r << 2);
            }
        } else {
            for (uint32_t i = 0; i < length; i++) {
                uint32_t addr = vdp->addr & 0xFFFF;
                g_md.vram[addr] = fill;
                vdp_update_tile_row(addr);
                vdp->addr += inc;
            }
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

void md_vdp_data_port(uint16_t value)
{
    MDVDP *vdp = &g_md.vdp;

    if (!vdp->dma_fill_pending && ((vdp->code & 0x0F) == 1)) {
        if ((md_inline_pending_start >= 0) && (md_inline_fb != NULL))
            md_inline_flush_pending();
        vdp_write_vram_word(value);
        return;
    }
    vdp_data_write(value);
}

void vdp_reset(void)
{
    memset(&g_md.vdp, 0, sizeof(MDVDP));
    memset(g_md.vram, 0, sizeof(g_md.vram));
    memset(vdp_tile_nonzero, 0, sizeof(vdp_tile_nonzero));
    memset(vdp_tile_opaque, 0, sizeof(vdp_tile_opaque));
    vdp_panel_sp_reset = 1;
    md_sprite_cache_valid = 0;
    memset(g_md.cram, 0, sizeof(g_md.cram));
    memset(g_md.vsram, 0, sizeof(g_md.vsram));
    g_md.vdp.regs[15] = 2;
    g_md.vdp.regs[10] = 0xFF;
    g_md.vdp.hint_counter = 0xFF;
    g_md.vdp.hblank_flag = 0;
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
    if (g_md.vdp.hblank_flag)
        status |= 0x0004; // HB: horizontal blanking
    if (((g_md.vdp.regs[12] & 0x06) == 0x06) && g_md.vdp.field)
        status |= 0x0010; // interlace field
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

    if ((md_inline_pending_start >= 0) && (md_inline_fb != NULL))
        md_inline_flush_pending();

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
static uint16_t md_sprite_pair[2][4][256];
static uint16_t md_sprite_pair_rev[2][4][256];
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
            for (int pri = 0; pri < 2; pri++) {
                uint16_t add_lo = pri ? 0x0080u : 0u;
                uint16_t add_hi = pri ? 0x8000u : 0u;
                uint16_t v = md_pair_idx[p][b];
                uint16_t vr = md_pair_idx_rev[p][b];
                uint16_t out = 0u;
                uint16_t outr = 0u;

                if (v & 0x00FFu)
                    out |= (uint16_t)((v & 0x00FFu) | add_lo);
                if (v & 0xFF00u)
                    out |= (uint16_t)((v & 0xFF00u) | add_hi);
                if (vr & 0x00FFu)
                    outr |= (uint16_t)((vr & 0x00FFu) | add_lo);
                if (vr & 0xFF00u)
                    outr |= (uint16_t)((vr & 0xFF00u) | add_hi);
                md_sprite_pair[pri][p][b] = out;
                md_sprite_pair_rev[pri][p][b] = outr;
            }
        }
    }
    md_pair_idx_ready = 1;
}

static inline void vdp_fill_row(uint8_t *row, int width, uint8_t color)
{
    memset(row, color, (size_t)width);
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

static inline void vdp_write_tile_opaque(uint8_t *row, int x, uint16_t p0, uint16_t p1, uint16_t p2, uint16_t p3)
{
    uint8_t *dst = row + x;

    if ((((uintptr_t)dst) & 3u) == 0) {
        uint32_t *d32 = (uint32_t *)(void *)dst;

        d32[0] = (uint32_t)p0 | ((uint32_t)p1 << 16);
        d32[1] = (uint32_t)p2 | ((uint32_t)p3 << 16);
    } else if (!(x & 1)) {
        uint16_t *d16 = (uint16_t *)(void *)dst;

        d16[0] = p0;
        d16[1] = p1;
        d16[2] = p2;
        d16[3] = p3;
    } else {
        dst[0] = (uint8_t)p0;
        dst[1] = (uint8_t)(p0 >> 8);
        dst[2] = (uint8_t)p1;
        dst[3] = (uint8_t)(p1 >> 8);
        dst[4] = (uint8_t)p2;
        dst[5] = (uint8_t)(p2 >> 8);
        dst[6] = (uint8_t)p3;
        dst[7] = (uint8_t)(p3 >> 8);
    }
}

static inline void vdp_write_tile_opaque8(uint8_t *row, int x, uint16_t p0, uint16_t p1, uint16_t p2,
                                          uint16_t p3, int aligned8)
{
    if (aligned8) {
        uint64_t v = (uint64_t)p0 | ((uint64_t)p1 << 16) | ((uint64_t)p2 << 32) |
                     ((uint64_t)p3 << 48);

        *(uint64_t *)(void *)(row + x) = v;
    } else {
        vdp_write_tile_opaque(row, x, p0, p1, p2, p3);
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
    int im2 = ((g_md.vdp.regs[12] & 0x06) == 0x06);
    int py_shift = im2 ? 4 : 3;
    int py_mask = im2 ? 15 : 7;
    int tile_mask = im2 ? 0x3FF : 0x7FF;
    int tile_shift = im2 ? 4 : 3;
    int vy = im2 ? ((y << 1) | g_md.vdp.field) : y;

    if (have_fixed) {
        if (is_window) {
            cur_px = x & 7;
            cur_tile_x = (x >> 3) & mask_x;
            cur_py = vy & py_mask;
            fixed_base = base + (uint32_t)(((vy >> py_shift) & mask_y) * cells_w) * 2u;
        } else {
            uint32_t offs = (uint32_t)(x - hscroll);
            int py_total = vy + fixed_vscroll;
            cur_px = (int)(offs & 7u);
            cur_tile_x = (int)((offs >> 3) & (uint32_t)mask_x);
            cur_py = py_total & py_mask;
            fixed_base = base + (uint32_t)(((py_total >> py_shift) & mask_y) * cells_w) * 2u;
        }
    }

    while (x < x1) {
        int px, py, tile_x, chunk;

        if (have_fixed && (cur_px == 0)) {
            while ((x + 8) <= x1) {
                uint32_t faddr = (fixed_base + ((uint32_t)cur_tile_x << 1)) & 0xFFFFu;
                uint16_t fentry = vram_read16(faddr);

                if ((int)((fentry >> 15) & 1) != priority) {
                    if (fentry & 0x8000u)
                        saw_high = 1;
                } else {
                    uint16_t ftile = fentry & tile_mask;
                    int fpalette = (fentry >> 13) & 3;
                    int fhflip = (fentry >> 11) & 1;
                    int fvflip = (fentry >> 12) & 1;
                    int fpy = fvflip ? (py_mask - cur_py) : cur_py;
                    uint32_t frow_idx = ((uint32_t)ftile << tile_shift) + (uint32_t)fpy;

                    {
                        uint32_t widx = frow_idx >> 4;
                        uint16_t bmask = (uint16_t)(1u << (frow_idx & 15u));

                        if (vdp_tile_opaque[widx] & bmask) {
                            uint32_t frow = frow_idx << 2;
                            uint8_t b0 = vram[frow];
                            uint8_t b1 = vram[frow + 1];
                            uint8_t b2 = vram[frow + 2];
                            uint8_t b3 = vram[frow + 3];
                            const uint16_t *fpair = md_pair_idx[fpalette];
                            const uint16_t *fpair_rev = md_pair_idx_rev[fpalette];
                            uint16_t p0, p1, p2, p3;

                            if (!fhflip) {
                                p0 = fpair[b0];
                                p1 = fpair[b1];
                                p2 = fpair[b2];
                                p3 = fpair[b3];
                            } else {
                                p0 = fpair_rev[b3];
                                p1 = fpair_rev[b2];
                                p2 = fpair_rev[b1];
                                p3 = fpair_rev[b0];
                            }
                            vdp_write_tile_opaque(row, x, p0, p1, p2, p3);
                        } else if (vdp_tile_nonzero[widx] & bmask) {
                            uint32_t frow = frow_idx << 2;
                            uint8_t b0 = vram[frow];
                            uint8_t b1 = vram[frow + 1];
                            uint8_t b2 = vram[frow + 2];
                            uint8_t b3 = vram[frow + 3];
                            const uint16_t *fpair = md_pair_idx[fpalette];
                            const uint16_t *fpair_rev = md_pair_idx_rev[fpalette];
                            uint16_t p0, p1, p2, p3;

                            if (!fhflip) {
                                p0 = fpair[b0];
                                p1 = fpair[b1];
                                p2 = fpair[b2];
                                p3 = fpair[b3];
                            } else {
                                p0 = fpair_rev[b3];
                                p1 = fpair_rev[b2];
                                p2 = fpair_rev[b1];
                                p3 = fpair_rev[b0];
                            }
                            vdp_put_tile_full(row, x, p0, p1, p2, p3);
                        }
                    }
                }
                x += 8;
                cur_tile_x = (cur_tile_x + 1) & mask_x;
            }
            if (x >= x1)
                break;
        }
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
                int py_total = vy + vscroll;
                tile_y = (py_total >> py_shift) & mask_y;
                py = py_total & py_mask;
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
            tile = entry & tile_mask;
            palette = (entry >> 13) & 3;
            hflip = (entry >> 11) & 1;
            vflip = (entry >> 12) & 1;

            if (vflip)
                py = py_mask - py;
            {
                uint32_t row_idx = ((uint32_t)tile << tile_shift) + (uint32_t)py;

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

/* Compact fixed-scroll, non-interlaced plane renderer used by inline
 * scanline rendering (3 Ninjas, Contra, HBlank games). It keeps the hot
 * scanline code footprint small for the PS2 instruction cache while matching
 * vdp_draw_plane_row() pixel-for-pixel. */
static int vdp_draw_plane_row_fixed(uint8_t *row, int x0, int x1, int y, uint32_t base, int cells_w, int cells_h,
                                    int hscroll, int fixed_vscroll, int priority)
{
    int mask_x = cells_w - 1;
    int mask_y = cells_h - 1;
    int py_total = y + fixed_vscroll;
    int cur_py = py_total & 7;
    int tile_y = (py_total >> 3) & mask_y;
    uint32_t fixed_base = (base + (uint32_t)(tile_y * cells_w) * 2u) & 0xFFFFu;
    uint32_t offs = (uint32_t)(x0 - hscroll);
    int cur_px = (int)(offs & 7u);
    int cur_tile_x = (int)((offs >> 3) & (uint32_t)mask_x);
    int x = x0;
    int saw_high = 0;
    const uint8_t *vram = g_md.vram;

    while (x < x1) {
        if (cur_px == 0) {
            while ((x + 8) <= x1) {
                uint32_t faddr = (fixed_base + ((uint32_t)cur_tile_x << 1)) & 0xFFFFu;
                uint16_t fentry = vram_read16(faddr);

                if ((int)((fentry >> 15) & 1) != priority) {
                    if (fentry & 0x8000u)
                        saw_high = 1;
                } else {
                    uint16_t ftile = fentry & 0x7FFu;
                    int fpalette = (fentry >> 13) & 3;
                    int fhflip = (fentry >> 11) & 1;
                    int fvflip = (fentry >> 12) & 1;
                    int fpy = fvflip ? (7 - cur_py) : cur_py;
                    uint32_t frow_idx = ((uint32_t)ftile << 3) + (uint32_t)fpy;
                    uint32_t widx = frow_idx >> 4;
                    uint16_t bmask = (uint16_t)(1u << (frow_idx & 15u));

                    if (vdp_tile_opaque[widx] & bmask) {
                        uint32_t frow = frow_idx << 2;
                        uint8_t b0 = vram[frow];
                        uint8_t b1 = vram[frow + 1];
                        uint8_t b2 = vram[frow + 2];
                        uint8_t b3 = vram[frow + 3];
                        const uint16_t *fpair = md_pair_idx[fpalette];
                        const uint16_t *fpair_rev = md_pair_idx_rev[fpalette];
                        uint16_t p0, p1, p2, p3;

                        if (!fhflip) {
                            p0 = fpair[b0];
                            p1 = fpair[b1];
                            p2 = fpair[b2];
                            p3 = fpair[b3];
                        } else {
                            p0 = fpair_rev[b3];
                            p1 = fpair_rev[b2];
                            p2 = fpair_rev[b1];
                            p3 = fpair_rev[b0];
                        }
                        vdp_write_tile_opaque(row, x, p0, p1, p2, p3);
                    } else if (vdp_tile_nonzero[widx] & bmask) {
                        uint32_t frow = frow_idx << 2;
                        uint8_t b0 = vram[frow];
                        uint8_t b1 = vram[frow + 1];
                        uint8_t b2 = vram[frow + 2];
                        uint8_t b3 = vram[frow + 3];
                        const uint16_t *fpair = md_pair_idx[fpalette];
                        const uint16_t *fpair_rev = md_pair_idx_rev[fpalette];
                        uint16_t p0, p1, p2, p3;

                        if (!fhflip) {
                            p0 = fpair[b0];
                            p1 = fpair[b1];
                            p2 = fpair[b2];
                            p3 = fpair[b3];
                        } else {
                            p0 = fpair_rev[b3];
                            p1 = fpair_rev[b2];
                            p2 = fpair_rev[b1];
                            p3 = fpair_rev[b0];
                        }
                        vdp_put_tile_full(row, x, p0, p1, p2, p3);
                    }
                }
                x += 8;
                cur_tile_x = (cur_tile_x + 1) & mask_x;
            }
            if (x >= x1)
                break;
        }
        {
            uint32_t addr = (fixed_base + ((uint32_t)cur_tile_x << 1)) & 0xFFFFu;
            uint16_t entry = vram_read16(addr);
            int chunk = 8 - cur_px;

            if (chunk > (x1 - x))
                chunk = x1 - x;
            if ((int)((entry >> 15) & 1) != priority) {
                if (entry & 0x8000u)
                    saw_high = 1;
            } else {
                uint16_t tile = entry & 0x7FFu;
                int palette = (entry >> 13) & 3;
                int hflip = (entry >> 11) & 1;
                int vflip = (entry >> 12) & 1;
                int py = vflip ? (7 - cur_py) : cur_py;
                uint32_t row_idx = ((uint32_t)tile << 3) + (uint32_t)py;

                if (vdp_tile_nonzero[row_idx >> 4] & (1u << (row_idx & 15u))) {
                    const uint8_t *tr = &vram[row_idx << 2];
                    uint8_t pal = (uint8_t)(palette << 4);

                    for (int i = 0; i < chunk; i++) {
                        int sx = hflip ? (7 - (cur_px + i)) : (cur_px + i);
                        uint8_t byte = tr[sx >> 1];
                        uint8_t pix = (sx & 1) ? (uint8_t)(byte & 0x0F) : (uint8_t)(byte >> 4);

                        if (pix)
                            row[x + i] = (uint8_t)(pal | pix);
                    }
                }
            }
            x += chunk;
            cur_px = 0;
            cur_tile_x = (cur_tile_x + 1) & mask_x;
        }
    }
    return saw_high;
}

static int vdp_draw_scan_plane_row(uint8_t *row, int x0, int x1, int y, uint32_t base, int cells_w, int cells_h,
                                   int hscroll, int fixed_vscroll, int vsram_scroll, int plane, int is_window,
                                   int priority)
{
    if (!vsram_scroll && ((g_md.vdp.regs[12] & 0x06) != 0x06))
        return vdp_draw_plane_row_fixed(row, x0, x1, y, base, cells_w, cells_h, hscroll, fixed_vscroll, priority);
    return vdp_draw_plane_row(row, x0, x1, y, base, cells_w, cells_h, hscroll, fixed_vscroll, vsram_scroll, plane,
                              is_window, priority);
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
    uint8_t im2_parity;
} MDSpriteInfo;

static MDSpriteInfo md_sprites[80];

static int vdp_collect_sprites_line(uint8_t *sp_buf, int y, int width, int sprite_count, int max_line_sprites,
                                    int *low_min_out, int *low_max_out, int *high_min_out, int *high_max_out,
                                    int *all_min_out, int *all_max_out)
{
    int sp_low = 0;
    int sp_high = 0;
    int sp_low_min = width;
    int sp_low_max = -1;
    int sp_high_min = width;
    int sp_high_max = -1;
    int sp_all_min = width;
    int sp_all_max = -1;

    int active_sprite_count = 0;
    int im2_mode = ((g_md.vdp.regs[12] & 0x06) == 0x06);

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

            if (im2_mode) {
                int vy_off = (src_y << 1) + sp->im2_parity;
                int vh = spr_h << 1;

                if (sp->vflip)
                    vy_off = vh - 1 - vy_off;
                cell_y = vy_off >> 4;
                py = vy_off & 15;
            } else {
                if (sp->vflip)
                    src_y = spr_h - 1 - src_y;
                cell_y = src_y >> 3;
                py = src_y & 7;
            }

            if (clip_x0 < sp_all_min)
                sp_all_min = clip_x0;
            if (clip_x1 - 1 > sp_all_max)
                sp_all_max = clip_x1 - 1;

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

            active_sprite_count++;

            {
                int pal = (base_color >> 4) & 3;
                int pri_idx = pri ? 1 : 0;
                int hflip = sp->hflip;
                const uint16_t *tab = hflip ? md_sprite_pair_rev[pri_idx][pal] : md_sprite_pair[pri_idx][pal];

                for (c = 0; c < w_cells; c++) {
                    int dest_base = sx + c * 8;
                    int src_cell = hflip ? (w_cells - 1 - c) : c;
                    uint16_t tile = (uint16_t)(sp->tile_base + src_cell * h_cells + cell_y);
                    uint32_t tile_row;
                    if (im2_mode)
                        tile_row = ((uint32_t)(tile & 0x3FF) << 6) + (uint32_t)py * 4u;
                    else
                        tile_row = ((uint32_t)(tile & 0x7FF) << 5) + (uint32_t)py * 4u;
                    int p0 = 0;
                    int p1 = 8;
                    int p;

                    if (dest_base < 0)
                        p0 = -dest_base;
                    if (dest_base + 8 > width)
                        p1 = width - dest_base;
                    if (p1 > 8)
                        p1 = 8;

                    if ((p0 == 0) && (p1 == 8)) {
                        const uint8_t *tr = &g_md.vram[tile_row];
                        uint16_t q0, q1, q2, q3;
                        int wrote = 0;

                        if (!hflip) {
                            q0 = tab[tr[0]];
                            q1 = tab[tr[1]];
                            q2 = tab[tr[2]];
                            q3 = tab[tr[3]];
                        } else {
                            q0 = tab[tr[3]];
                            q1 = tab[tr[2]];
                            q2 = tab[tr[1]];
                            q3 = tab[tr[0]];
                        }
                        {
                            uint16_t qs[4];
                            int qi;

                            qs[0] = q0;
                            qs[1] = q1;
                            qs[2] = q2;
                            qs[3] = q3;
                            for (qi = 0; qi < 4; qi++) {
                                uint16_t col = qs[qi];
                                int xs = dest_base + qi * 2;

                                if (!col)
                                    continue;
                                if ((col & 0x00FFu) && (sp_buf[xs] == 0)) {
                                    sp_buf[xs] = (uint8_t)col;
                                    wrote = 1;
                                }
                                if ((col & 0xFF00u) && (sp_buf[xs + 1] == 0)) {
                                    sp_buf[xs + 1] = (uint8_t)(col >> 8);
                                    wrote = 1;
                                }
                            }
                        }
                        if (wrote) {
                            if (pri)
                                sp_high = 1;
                            else
                                sp_low = 1;
                        }
                    } else {
                        for (p = p0; p < p1; p++) {
                            int sx_pos = dest_base + p;
                            int src_p = hflip ? (7 - p) : p;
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
    }

    *low_min_out = sp_low_min;
    *low_max_out = sp_low_max;
    *high_min_out = sp_high_min;
    *high_max_out = sp_high_max;
    *all_min_out = sp_all_min;
    *all_max_out = sp_all_max;
    return sp_low | (sp_high << 1);
}

static void vdp_draw_partial_pixels(uint8_t *row, int x, int chunk, int px, const uint8_t *tr, int hflip,
                                    const uint16_t *pair, const uint16_t *pair_rev)
{
    int i = 0;

    if (!hflip) {
        if ((px & 1) && (i < chunk)) {
            uint8_t byte = tr[(px + i) >> 1];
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
                uint8_t byte = tr[sx >> 1];

                vdp_put_pair(row, pos, pair[byte], aligned);
                i += 2;
            }
            if (i < chunk) {
                int sx = px + i;
                uint8_t byte = tr[sx >> 1];
                uint8_t color = (uint8_t)pair[byte];

                if (color)
                    row[x + i] = color;
            }
        }
    } else {
        int sx = 7 - px;

        if (!(sx & 1) && (i < chunk)) {
            uint8_t byte = tr[sx >> 1];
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
                uint8_t byte = tr[sx >> 1];

                vdp_put_pair(row, pos, pair_rev[byte], aligned);
                i += 2;
                sx -= 2;
            }
            if (i < chunk) {
                uint8_t byte = tr[sx >> 1];
                uint8_t color = (uint8_t)(pair[byte] >> 8);

                if (color)
                    row[x + i] = color;
            }
        }
    }
}

static void vdp_draw_plane_panel(uint8_t *row0, int stride, int y0, int count, int x0, int x1, uint32_t base,
                                 int cells_w, int cells_h, const int *hscrolls, int fixed_vscroll,
                                 uint8_t *high_flags)
{
    int mask_x = cells_w - 1;
    int mask_y = cells_h - 1;
    const uint8_t *vram = g_md.vram;
    int y_end = y0 + count;
    int y = y0;
    int im2 = ((g_md.vdp.regs[12] & 0x06) == 0x06);
    int field = g_md.vdp.field;
    int py_shift = im2 ? 4 : 3;
    int py_mask = im2 ? 15 : 7;
    int py_step = im2 ? 2 : 1;
    int tile_mask = im2 ? 0x3FF : 0x7FF;
    int tile_shift = im2 ? 4 : 3;
    int tile_byte_shift = im2 ? 6 : 5;
    int align8_base = ((((uintptr_t)row0) & 7u) == 0u) && ((stride & 7) == 0);

    while (y < y_end) {
        int vy = im2 ? ((y << 1) | field) : y;
        int py_total = vy + fixed_vscroll;
        int tile_y = (py_total >> py_shift) & mask_y;
        int py0 = py_total & py_mask;
        int hs = hscrolls[y - y0];
        int seg_end = y + 1;
        int nseg;
        uint32_t fixed_base;
        uint32_t offs;
        int x;
        int px;
        int tile_x;

        while (seg_end < y_end) {
            int vy2 = im2 ? ((seg_end << 1) | field) : seg_end;
            int pt = vy2 + fixed_vscroll;

            if (((pt >> py_shift) & mask_y) != tile_y)
                break;
            if (hscrolls[seg_end - y0] != hs)
                break;
            seg_end++;
        }
        nseg = seg_end - y;
        fixed_base = (base + (uint32_t)(tile_y * cells_w) * 2u) & 0xFFFFu;
        offs = (uint32_t)(x0 - hs);
        x = x0;
        px = (int)(offs & 7u);
        tile_x = (int)((offs >> 3) & (uint32_t)mask_x);

        while (x < x1) {
            int chunk = 8 - px;
            uint32_t eaddr;
            uint16_t entry;

            if (chunk > (x1 - x))
                chunk = x1 - x;
            eaddr = (fixed_base + ((uint32_t)tile_x << 1)) & 0xFFFFu;
            entry = (uint16_t)(((uint16_t)vram[eaddr] << 8) | vram[(eaddr + 1u) & 0xFFFFu]);

            if (entry & 0x8000u) {
                for (int k = 0; k < nseg; k++)
                    high_flags[(y - y0) + k] = 1;
            } else {
                uint16_t tile = entry & tile_mask;
                int palette = (entry >> 13) & 3;
                int hflip = (entry >> 11) & 1;
                int vflip = (entry >> 12) & 1;
                const uint16_t *pair = md_pair_idx[palette];
                const uint16_t *pair_rev = md_pair_idx_rev[palette];

                if ((px == 0) && (chunk == 8)) {
                    uint32_t rowbase = (uint32_t)tile << tile_shift;
                    uint32_t widx = rowbase >> 4;
                    uint32_t bidx = rowbase & 15u;
                    uint32_t nz = (uint32_t)vdp_tile_nonzero[widx] >> bidx;
                    uint32_t op = (uint32_t)vdp_tile_opaque[widx] >> bidx;

                    if (nz) {
                        const uint8_t *tdata = vram + ((uint32_t)tile << tile_byte_shift);
                        uint8_t *row = row0 + (size_t)(y - y0) * (size_t)stride;

                        {
                            int py = vflip ? (py_mask - py0) : py0;
                            int py_inc = vflip ? -py_step : py_step;
                            for (int k = 0; k < nseg; k++) {
                                uint32_t bm = 1u << py;
                                const uint8_t *tr = tdata + ((uint32_t)py << 2);

                                if (op & bm) {
                                    uint8_t b0 = tr[0];
                                    uint8_t b1 = tr[1];
                                    uint8_t b2 = tr[2];
                                    uint8_t b3 = tr[3];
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
                                    vdp_write_tile_opaque8(row, x, p0, p1, p2, p3,
                                                           align8_base && ((x & 7) == 0));
                                } else if (nz & bm) {
                                    uint8_t b0 = tr[0];
                                    uint8_t b1 = tr[1];
                                    uint8_t b2 = tr[2];
                                    uint8_t b3 = tr[3];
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
                                    vdp_put_tile_full(row, x, p0, p1, p2, p3);
                                }
                                row += stride;
                                py += py_inc;
                            }
                        }
                    }
                } else {
                    uint32_t rowbase = (uint32_t)tile << tile_shift;
                    uint32_t widx = rowbase >> 4;
                    uint32_t bidx = rowbase & 15u;
                    uint32_t nz = (uint32_t)vdp_tile_nonzero[widx] >> bidx;

                    if (nz) {
                        const uint8_t *tdata = vram + ((uint32_t)tile << tile_byte_shift);
                        uint8_t *row = row0 + (size_t)(y - y0) * (size_t)stride;

                        for (int k = 0; k < nseg; k++) {
                            int p = py0 + k * py_step;
                            int py = vflip ? (py_mask - p) : p;

                            if (nz & (1u << py))
                                vdp_draw_partial_pixels(row, x, chunk, px, tdata + ((uint32_t)py << 2), hflip, pair,
                                                        pair_rev);
                            row += stride;
                        }
                    }
                }
            }
            x += chunk;
            tile_x = (tile_x + 1) & mask_x;
            px = 0;
        }
        y = seg_end;
    }
}

static uint8_t vdp_parse_sprites(MDVDP *vdp, int max_sprites)
{
    int im2 = ((vdp->regs[12] & 0x06) == 0x06);
    uint32_t sat_base = (uint32_t)(vdp->regs[5] & 0x7F) << 9;
    uint8_t sprite_count = 0;
    int index = 0;
    int entries_used = 0;

    if (md_sprite_cache_valid && (md_sprite_cache_epoch == md_sat_write_epoch) &&
        (md_sprite_cache_sat_base == sat_base) && (md_sprite_cache_reg12 == vdp->regs[12]) &&
        (md_sprite_cache_field == vdp->field) && (md_sprite_cache_max == max_sprites))
        return (uint8_t)md_sprite_cache_count;

    while ((entries_used < max_sprites) && (index < max_sprites)) {
        uint32_t base = sat_base + (uint32_t)index * 8;
        uint16_t raw_y = vram_read16(base);
        int sy;
        uint8_t im2_parity = 0;
        if (im2) {
            int base_y = (int)(raw_y & 0x3FF) - 258 - (int)vdp->field;
            sy = (base_y >= 0) ? ((base_y + 1) >> 1) : (base_y / 2);
            im2_parity = (uint8_t)((raw_y - vdp->field) & 1);
        } else {
            sy = (int)(raw_y & 0x1FF) - 128;
        }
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
        sp->tile_base = (uint16_t)(attr & (im2 ? 0x3FF : 0x7FF));
        sp->w_cells = (uint8_t)w_cells;
        sp->h_cells = (uint8_t)h_cells;
        sp->hflip = (uint8_t)((attr >> 11) & 1);
        sp->vflip = (uint8_t)((attr >> 12) & 1);
        sp->pri = (uint8_t)((attr & 0x8000) ? 0x80 : 0);
        sp->base_color = (uint8_t)((((attr >> 13) & 3) << 4) | sp->pri);
        sp->im2_parity = im2_parity;
        entries_used++;
        if (link == 0)
            break;
        index = link;
    }
    md_sprite_cache_epoch = md_sat_write_epoch;
    md_sprite_cache_sat_base = sat_base;
    md_sprite_cache_reg12 = vdp->regs[12];
    md_sprite_cache_field = vdp->field;
    md_sprite_cache_max = max_sprites;
    md_sprite_cache_count = sprite_count;
    md_sprite_cache_valid = 1;
    return sprite_count;
}

static void vdp_render_lines(uint8_t *framebuffer, int stride, int y_start, int y_end)
{
    MDVDP *vdp = &g_md.vdp;
    int width = vdp_get_width();
    int h40 = (width == 320);
    int plane_cells_w = 32;
    int plane_cells_h = 32;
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

    uint8_t sprite_count = vdp_parse_sprites(vdp, max_sprites);

    if (!(vdp->regs[1] & 0x40)) {
        for (int y = y_start; y < y_end; y++)
            vdp_fill_row(&framebuffer[y * stride], width, bg);
        return;
    }

    {
        int no_win_h = win_hdir ? (win_x >= width) : (win_x == 0);

        if (!vsram_scroll) {
            uint8_t hflags_b[8];
            uint8_t hflags_a[8];
            int hs_zero[8] = {0, 0, 0, 0, 0, 0, 0, 0};
            int wx0 = 0;
            int wx1 = 0;
            int has_win = 0;
            int hs_b_arr[8];
            int hs_a_arr[8];
            int spr_flags[8];
            int low_min_arr[8];
            int low_max_arr[8];
            int high_min_arr[8];
            int high_max_arr[8];
            int all_min_arr[8];
            int all_max_arr[8];

            if (!no_win_h) {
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
                has_win = (wx1 > wx0);
            }
            if (vdp_panel_sp_reset) {
                memset(md_panel_sp, 0, sizeof(md_panel_sp));
                for (int i = 0; i < 8; i++) {
                    md_panel_sp_min[i] = 0;
                    md_panel_sp_max[i] = -1;
                }
                vdp_panel_sp_reset = 0;
            }
            for (int y0 = y_start; y0 < y_end;) {
                int n = y_end - y0;
                int flags;

                if (n > 8)
                    n = 8;
                if ((win_y > y0) && (win_y < y0 + n))
                    n = win_y - y0;
                for (int j = 0; j < n; j++) {
                    int y = y0 + j;
                    int scroll_line = (hscroll_mode == 3) ? y : ((hscroll_mode == 2) ? (y & ~7) : 0);
                    uint8_t *row = &framebuffer[y * stride];

                    hs_a_arr[j] = vram_read16(hscroll_base + (uint32_t)scroll_line * 4) & 0x3FF;
                    hs_b_arr[j] = vram_read16(hscroll_base + (uint32_t)scroll_line * 4 + 2) & 0x3FF;
                    hflags_a[j] = 0;
                    hflags_b[j] = 0;
                    vdp_fill_row(row, width, bg);
                    if (md_panel_sp_max[j] >= md_panel_sp_min[j])
                        memset(md_panel_sp[j] + md_panel_sp_min[j], 0,
                               (size_t)(md_panel_sp_max[j] - md_panel_sp_min[j] + 1));
                    flags = vdp_collect_sprites_line(md_panel_sp[j], y, width, sprite_count, max_line_sprites,
                                                     &low_min_arr[j], &low_max_arr[j], &high_min_arr[j],
                                                     &high_max_arr[j], &all_min_arr[j], &all_max_arr[j]);
                    md_panel_sp_min[j] = all_min_arr[j];
                    md_panel_sp_max[j] = all_max_arr[j];
                    spr_flags[j] = flags;
                }

                vdp_draw_plane_panel(&framebuffer[y0 * stride], stride, y0, n, 0, width, plane_b_base,
                                     plane_cells_w, plane_cells_h, hs_b_arr, fixed_vscroll_b, hflags_b);
                if ((y0 < win_y) != (win_vdir != 0)) {
                    vdp_draw_plane_panel(&framebuffer[y0 * stride], stride, y0, n, 0, width, window_base,
                                         win_w, plane_cells_h, hs_zero, 0, hflags_a);
                } else if (has_win) {
                    if (wx0 > 0)
                        vdp_draw_plane_panel(&framebuffer[y0 * stride], stride, y0, n, 0, wx0, plane_a_base,
                                             plane_cells_w, plane_cells_h, hs_a_arr, fixed_vscroll_a, hflags_a);
                    vdp_draw_plane_panel(&framebuffer[y0 * stride], stride, y0, n, wx0, wx1, window_base,
                                         win_w, plane_cells_h, hs_zero, 0, hflags_a);
                    if (wx1 < width)
                        vdp_draw_plane_panel(&framebuffer[y0 * stride], stride, y0, n, wx1, width, plane_a_base,
                                             plane_cells_w, plane_cells_h, hs_a_arr, fixed_vscroll_a, hflags_a);
                } else {
                    vdp_draw_plane_panel(&framebuffer[y0 * stride], stride, y0, n, 0, width, plane_a_base,
                                         plane_cells_w, plane_cells_h, hs_a_arr, fixed_vscroll_a, hflags_a);
                }
                for (int j = 0; j < n; j++) {
                    if (spr_flags[j] & 1) {
                        uint8_t *row = &framebuffer[(y0 + j) * stride];
                        int sx0 = low_min_arr[j];
                        int sx1 = low_max_arr[j];

                        for (int x = sx0; x <= sx1; x++) {
                            uint8_t v = md_panel_sp[j][x];

                            if (v && !(v & 0x80))
                                row[x] = v & 0x3F;
                        }
                    }
                }
                for (int j = 0; j < n; j++) {
                    int need1 = hflags_b[j] || hflags_a[j] || (spr_flags[j] & 2);

                    if (!need1)
                        continue;
                    {
                        int y = y0 + j;
                        uint8_t *row = &framebuffer[y * stride];

                        if (hflags_b[j])
                            vdp_draw_plane_row(row, 0, width, y, plane_b_base, plane_cells_w, plane_cells_h,
                                               hs_b_arr[j], fixed_vscroll_b, 0, 1, 0, 1);
                        if (hflags_a[j]) {
                            if ((y < win_y) != (win_vdir != 0)) {
                                vdp_draw_plane_row(row, 0, width, y, window_base, win_w, plane_cells_h,
                                                   0, 0, 0, 0, 1, 1);
                            } else if (has_win) {
                                if (wx0 > 0)
                                    vdp_draw_plane_row(row, 0, wx0, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                       hs_a_arr[j], fixed_vscroll_a, 0, 0, 0, 1);
                                vdp_draw_plane_row(row, wx0, wx1, y, window_base, win_w, plane_cells_h,
                                                   0, 0, 0, 0, 1, 1);
                                if (wx1 < width)
                                    vdp_draw_plane_row(row, wx1, width, y, plane_a_base, plane_cells_w,
                                                       plane_cells_h, hs_a_arr[j], fixed_vscroll_a, 0, 0, 0, 1);
                            } else {
                                vdp_draw_plane_row(row, 0, width, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                   hs_a_arr[j], fixed_vscroll_a, 0, 0, 0, 1);
                            }
                        }
                        if (spr_flags[j] & 2) {
                            int sx0 = high_min_arr[j];
                            int sx1 = high_max_arr[j];

                            for (int x = sx0; x <= sx1; x++) {
                                uint8_t v = md_panel_sp[j][x];

                                if (v && (v & 0x80))
                                    row[x] = v & 0x3F;
                            }
                        }
                    }
                }
                y0 += n;
            }
            return;
        }
    }

    for (int y = y_start; y < y_end; y++) {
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
            int dummy_min, dummy_max;
            int flags = vdp_collect_sprites_line(sp_buf, y, width, sprite_count, max_line_sprites,
                                                 &sp_low_min, &sp_low_max, &sp_high_min, &sp_high_max,
                                                 &dummy_min, &dummy_max);

            sp_low = flags & 1;
            sp_high = (flags >> 1) & 1;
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

void vdp_render_frame(uint8_t *framebuffer, int stride)
{
    vdp_render_lines(framebuffer, stride, 0, vdp_get_height());
}

static uint8_t controller_read(int port)
{
    uint16_t pad = (port == 0) ? g_md.pad1 : g_md.pad2;
    int th = (g_md.io_ctrl[port] & 0x40) ? ((g_md.io_data[port] & 0x40) != 0) : 1;
    int phase = g_md.pad_th_phase[port];
    uint8_t res = (uint8_t)(th ? 0x40 : 0x00);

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
            uint8_t data = 0x3F;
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

static int md_line_cycles;

static void md_z80_reset_released(void)
{
    int i;

    /* The Z80 starts executing as soon as reset is released while the 68k
     * owns the bus. Advance a short slice immediately so 68k code that polls
     * Z80 RAM right after releasing reset sees initialized driver values even
     * though the rest of the frame's Z80 time is batched in md_sound_generate. */
    if (g_md.z80_bus_req || !g_md.z80_reset)
        return;
    for (i = 0; i < 16; i++)
        md_sound_z80_early();
}

static uint16_t vdp_hv_counter(void)
{
    uint8_t v = g_md.vdp.scanline;
    uint8_t h = 0;

    if (md_line_cycles > 0) {
        int c = g_md.cpu.cycles;
        int hv;

        if (c < 0)
            c = 0;
        if (c > md_line_cycles)
            c = md_line_cycles;
        hv = (c * 256) / md_line_cycles;
        if (hv > 255)
            hv = 255;
        h = (uint8_t)hv;
    }
    return (uint16_t)(((uint16_t)v << 8) | h);
}

static uint32_t rom_index(uint32_t addr)
{
    if (g_md.rom_size == 0)
        return 0;
    if (g_md.mapper_ssf2 || !g_md.rom_mask) {
        uint32_t seg = g_md.rom_seg[(addr >> 16) & 0x3F];

        if (seg == 0xFFFFFFFFu)
            return seg;
        return seg + (addr & 0xFFFFu);
    }
    if (g_md.rom_mask)
        return addr & g_md.rom_mask;
    return addr % g_md.rom_size;
}

static inline uint8_t md_rom_read8(uint32_t addr)
{
    uint32_t idx;

    if (g_md.rom_no_mirror && (addr >= g_md.rom_size))
        return 0xFF;
    idx = rom_index(addr);
    if (idx >= g_md.rom_size)
        return 0xFF;
    return g_md.rom[idx];
}

uint8_t md_read8(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr < 0x400000) {
        if (g_md.rom != NULL) {
            if (g_md.mapper_ssf2 || !g_md.rom_mask) {
                const uint8_t *p = g_md.rom_seg_ptr[(addr >> 16) & 0x3F];

                if (p != NULL)
                    return p[addr & 0xFFFF];
            }
            return md_rom_read8(addr);
        }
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
        if (a >= 0x08) {
            uint16_t hv = vdp_hv_counter();
            return odd ? (uint8_t)(hv & 0xFF) : (uint8_t)(hv >> 8);
        }
        return 0;
    }
    return g_md.last_io_value;
}

uint16_t md_read16(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;
    uint8_t hi, lo;

    if (addr < 0x400000) {
        uint8_t hi8, lo8;

        if (g_md.rom == NULL)
            return 0;
        if (g_md.mapper_ssf2 || !g_md.rom_mask) {
            const uint8_t *p = g_md.rom_seg_ptr[(addr >> 16) & 0x3F];
            uint32_t off = addr & 0xFFFF;

            if ((p != NULL) && (off <= 0xFFFEu))
                return (uint16_t)(((uint16_t)p[off] << 8) | p[off + 1]);
            if ((p != NULL) && ((addr + 1) < 0x400000)) {
                const uint8_t *p2 = g_md.rom_seg_ptr[((addr + 1) >> 16) & 0x3F];

                if (p2 != NULL)
                    return (uint16_t)(((uint16_t)p[off] << 8) | p2[0]);
            }
        }
        hi8 = md_rom_read8(addr);
        lo8 = ((addr + 1) < 0x400000) ? md_rom_read8(addr + 1) : 0xFF;
        return (uint16_t)(((uint16_t)hi8 << 8) | lo8);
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
            return vdp_hv_counter();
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

static void ssf2_update_seg_ptr(uint32_t seg)
{
    uint32_t off = g_md.rom_seg[seg];

    if ((g_md.rom != NULL) && (off != 0xFFFFFFFFu) && (off < g_md.rom_size) &&
        ((g_md.rom_size - off) >= 0x10000u))
        g_md.rom_seg_ptr[seg] = g_md.rom + off;
    else
        g_md.rom_seg_ptr[seg] = NULL;
}

static void ssf2_mapper_write(uint32_t addr, uint8_t value)
{
    uint32_t low = addr & 0xFFu;
    uint32_t padded = 0x10000u;
    uint32_t src;
    uint32_t base;
    int i;

    if ((low & 0x0Eu) == 0)
        return;
    while (padded < g_md.rom_size)
        padded <<= 1;
    src = ((uint32_t)value << 19) & (padded - 1u);
    base = (low << 2) & 0x38u;
    for (i = 0; i < 8; i++) {
        g_md.rom_seg[base + (uint32_t)i] = src + ((uint32_t)i << 16);
        ssf2_update_seg_ptr(base + (uint32_t)i);
    }
}

void md_write8(uint32_t address, uint8_t value)
{
    uint32_t addr = address & 0xFFFFFF;

    if ((addr >= 0xA130F0u) && (addr <= 0xA130FFu)) {
        if (g_md.mapper_ssf2)
            ssf2_mapper_write(addr, value);
        return;
    }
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
            uint8_t oldr = g_md.z80_reset;
            if (!r && g_md.z80_reset)
                md_sound_z80_reset();
            g_md.z80_reset = r;
            if (r && !oldr)
                md_z80_reset_released();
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
            uint8_t oldr = g_md.z80_reset;
            if (!r && g_md.z80_reset)
                md_sound_z80_reset();
            g_md.z80_reset = r;
            if (r && !oldr)
                md_z80_reset_released();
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

/* Sonic & Knuckles exposes its own 2 MB ROM at $000000-$1FFFFF while
 * $200000-$3FFFFF belongs to the lock-on slot (open bus when empty).  The
 * standalone cartridge must not mirror its ROM into that upper window or the
 * boot code falsely detects a locked-on cartridge and enters Blue Sphere. */
static uint8_t md_rom_is_sonic_knuckles(void)
{
    static const char title[] = "SONIC & KNUCKLES";
    const uint32_t title_len = sizeof(title) - 1u;
    uint32_t pos, i;

    if ((g_md.rom == NULL) || (g_md.rom_size < 0x150u))
        return 0;
    for (pos = 0x120; (pos + title_len) <= 0x150u; pos++) {
        for (i = 0; i < title_len; i++) {
            if (g_md.rom[pos + i] != (uint8_t)title[i])
                break;
        }
        if (i == title_len)
            return 1;
    }
    return 0;
}

static uint8_t md_header_has_ci(uint32_t start, uint32_t end, const char *text)
{
    uint32_t text_len = (uint32_t)strlen(text);
    uint32_t pos, i;

    if ((g_md.rom == NULL) || (g_md.rom_size < end))
        return 0;
    for (pos = start; (pos + text_len) <= end; pos++) {
        for (i = 0; i < text_len; i++) {
            uint8_t a = g_md.rom[pos + i];
            uint8_t b = (uint8_t)text[i];

            if ((a >= 'a') && (a <= 'z'))
                a = (uint8_t)(a - 'a' + 'A');
            if ((b >= 'a') && (b <= 'z'))
                b = (uint8_t)(b - 'a' + 'A');
            if (a != b)
                break;
        }
        if (i == text_len)
            return 1;
    }
    return 0;
}

static uint8_t md_rom_is_super_street_fighter2(void)
{
    return md_header_has_ci(0x100, 0x200, "SUPER STREET FIGHTER2") ||
           md_header_has_ci(0x100, 0x200, "SUPER STREET FIGHTER 2") ||
           md_header_has_ci(0x100, 0x200, "SUPER STREET FIGHTER II") ||
           md_header_has_ci(0x100, 0x200, "STREET FIGHTER");
}

void md_machine_reset(void)
{
    uint32_t i;

    g_md.rom_no_mirror = md_rom_is_sonic_knuckles();
    g_md.mapper_ssf2 = md_rom_is_super_street_fighter2();
    for (i = 0; i < 64; i++) {
        uint32_t off = i << 16;

        if (g_md.mapper_ssf2)
            g_md.rom_seg[i] = off;
        else if (g_md.rom_mask)
            g_md.rom_seg[i] = off & g_md.rom_mask;
        else if (off < g_md.rom_size)
            g_md.rom_seg[i] = off;
        else
            g_md.rom_seg[i] = 0xFFFFFFFFu;
        g_md.rom_seg_ptr[i] = NULL;
    }
    if (g_md.mapper_ssf2 || ((g_md.rom_size != 0) && (g_md.rom_mask == 0))) {
        for (i = 0; i < 64; i++)
            ssf2_update_seg_ptr(i);
    }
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


static void vdp_render_scanline_now(uint8_t *framebuffer, int stride, int y)
{
    MDVDP *vdp = &g_md.vdp;
    int width = vdp_get_width();
    int h40 = (width == 320);
    int plane_cells_w = 32;
    int plane_cells_h = 32;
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
    uint8_t bg = vdp->regs[7] & 0x3F;
    uint8_t sp_buf[MD_SCREEN_MAX_W];
    uint8_t *row = &framebuffer[y * stride];
    int scroll_line = (hscroll_mode == 3) ? y : ((hscroll_mode == 2) ? (y & ~7) : 0);
    int hscroll_a = vram_read16(hscroll_base + (uint32_t)scroll_line * 4) & 0x3FF;
    int hscroll_b = vram_read16(hscroll_base + (uint32_t)scroll_line * 4 + 2) & 0x3FF;
    int sp_low = 0, sp_high = 0;
    int sp_low_min = width, sp_low_max = -1;
    int sp_high_min = width, sp_high_max = -1;
    int win_v = ((y < win_y) != (win_vdir != 0));
    int wx0 = 0, wx1 = 0;
    uint8_t sprite_count;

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

    if (!(vdp->regs[1] & 0x40)) {
        vdp_fill_row(row, width, bg);
        return;
    }

    vdp_fill_row(row, width, bg);
    memset(sp_buf, 0, (size_t)width);
    sprite_count = vdp_parse_sprites(vdp, max_sprites);
    {
        int dummy_min, dummy_max;
        int flags = vdp_collect_sprites_line(sp_buf, y, width, sprite_count, max_line_sprites,
                                             &sp_low_min, &sp_low_max, &sp_high_min, &sp_high_max,
                                             &dummy_min, &dummy_max);
        sp_low = flags & 1;
        sp_high = (flags >> 1) & 1;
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
        int high_b = 0, high_a = 0;
        for (int pass = 0; pass < 2; pass++) {
            int need_sprites = (pass == 0) ? sp_low : sp_high;
            if ((pass == 1) && !high_b && !high_a && !need_sprites)
                break;
            if ((pass == 0) || high_b) {
                int hb = vdp_draw_scan_plane_row(row, 0, width, y, plane_b_base, plane_cells_w, plane_cells_h,
                                                 hscroll_b, fixed_vscroll_b, vsram_scroll, 1, 0, pass);
                if (pass == 0)
                    high_b = hb;
            }
            if ((pass == 0) || high_a) {
                int ha = 0;
                if (win_v) {
                    ha = vdp_draw_scan_plane_row(row, 0, width, y, window_base, win_w, plane_cells_h, 0, 0, 0, 0, 1, pass);
                } else if (wx1 > wx0) {
                    if (wx0 > 0)
                        ha |= vdp_draw_scan_plane_row(row, 0, wx0, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                      hscroll_a, fixed_vscroll_a, vsram_scroll, 0, 0, pass);
                    ha |= vdp_draw_scan_plane_row(row, wx0, wx1, y, window_base, win_w, plane_cells_h, 0, 0, 0, 0, 1, pass);
                    if (wx1 < width)
                        ha |= vdp_draw_scan_plane_row(row, wx1, width, y, plane_a_base, plane_cells_w, plane_cells_h,
                                                      hscroll_a, fixed_vscroll_a, vsram_scroll, 0, 0, pass);
                } else {
                    ha = vdp_draw_scan_plane_row(row, 0, width, y, plane_a_base, plane_cells_w, plane_cells_h,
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

static void md_inline_flush_pending(void)
{
    if ((md_inline_pending_start < 0) || (md_inline_fb == NULL))
        return;
    if (!(g_md.vdp.regs[11] & 4)) {
        vdp_render_lines(md_inline_fb, md_inline_stride, md_inline_pending_start, md_inline_pending_end);
    } else {
        for (int y = md_inline_pending_start; y < md_inline_pending_end; y++)
            vdp_render_scanline_now(md_inline_fb, md_inline_stride, y);
    }
    md_inline_pending_start = -1;
    md_inline_pending_end = -1;
}

void md_run_frame(uint8_t *framebuffer, int stride)
{
    MDVDP *vdp = &g_md.vdp;
    int rendered_inline = 0;

    md_sound_begin_frame();
    if ((vdp->regs[12] & 0x06) == 0x06)
        vdp->field ^= 1;
    else
        vdp->field = 0;
    vdp->vblank_active = 0;
    vdp->status &= ~0x80;
    vdp->scanline = 0;
    md_line_cycles = 0;
    g_md.io_cycle_base = g_md.frame_cycle;
    if (vdp->regs[0] & 0x10) {
        int height = vdp_get_height();
        int base_cycles = 104000 / height;
        int extra = 104000 - base_cycles * height;
        int carry = 0;

        vdp->hint_counter = vdp->regs[10];
        rendered_inline = 1;
        md_inline_fb = framebuffer;
        md_inline_stride = stride;
        md_inline_pending_start = -1;
        md_inline_pending_end = -1;
        for (int y = 0; y < height; y++) {
            int line_cycles = base_cycles + ((y < extra) ? 1 : 0);
            int target;

            if (vdp->hint_counter == 0) {
                vdp->hint_counter = vdp->regs[10];
                if (vdp->regs[0] & 0x10)
                    m68k_set_irq(4);
            } else {
                vdp->hint_counter--;
            }
            target = line_cycles - carry;
            if (target < 1)
                target = 1;
            vdp->hblank_flag = 1;
            vdp->scanline = (uint8_t)y;
            md_line_cycles = line_cycles;
            m68k_run(target);
            carry = g_md.cpu.cycles - target;
            if (carry < 0)
                carry = 0;
            if (md_inline_pending_start < 0)
                md_inline_pending_start = y;
            md_inline_pending_end = y + 1;
        }
        md_inline_flush_pending();
        md_inline_fb = NULL;
    } else {
        vdp->hblank_flag = 0;
        m68k_run(104000);
    }

    vdp->hblank_flag = 0;
    if (rendered_inline) {
        vdp->scanline = (uint8_t)vdp_get_height();
        md_line_cycles = 0;
    }
    vdp->vblank_active = 1;
    vdp->status |= 0x80;
    if (vdp->regs[1] & 0x20)
        m68k_set_irq(6);
    md_sound_z80_vblank();
    g_md.io_cycle_base = g_md.frame_cycle + 104000;
    m68k_run(24000);
    g_md.frame_cycle += 128000;

    if (!rendered_inline)
        vdp_render_frame(framebuffer, stride);

    vdp->vblank_active = 0;
    vdp->status &= ~0x80;
    g_md.cpu.pending_irq = 0;
}
