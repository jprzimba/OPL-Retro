#include "md.h"
#include "md_sound.h"
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Constants                                                                  */
/* -------------------------------------------------------------------------- */

/* NTSC Mega Drive clocks. */
#define Z80_CLOCK       3579545u
#define YM_SAMPLE_RATE  53267u
#define OUT_SAMPLE_RATE 48000u

/* Chip sample -> 48 kHz output resampler step in Q16. */
#define RESAMPLE_STEP_Q16 ((((uint64_t)YM_SAMPLE_RATE) << 16) / OUT_SAMPLE_RATE)

/* YM2612 envelope attenuation (0.125 dB per unit). */
#define YM_ENV_QUIET 832

#if defined(__GNUC__)
#define MD_ALWAYS_INLINE __attribute__((always_inline)) inline
#define MD_NOINLINE      __attribute__((noinline))
#else
#define MD_ALWAYS_INLINE inline
#define MD_NOINLINE
#endif

/* -------------------------------------------------------------------------- */
/* Z80 CPU                                                                    */
/* -------------------------------------------------------------------------- */

static uint32_t z80_acc;

typedef struct
{
    uint8_t a, f, b, c, d, e, h, l;
    uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
    uint16_t ix, iy, sp, pc;
    uint8_t i, r, iff1, iff2, im;
    int halted;
} Z80;

static Z80 z80;
static uint8_t z80_parity[256];
static uint8_t z80_szx[256];
static int z80_tables_ready;

#define ZF_S 0x80
#define ZF_Z 0x40
#define ZF_Y 0x20
#define ZF_H 0x10
#define ZF_X 0x08
#define ZF_P 0x04
#define ZF_N 0x02
#define ZF_C 0x01

/* Z80 memory map:
 *   0000-3FFF  Z80 RAM (8KB mirrored)
 *   4000-5FFF  YM2612 ports (A0/A1)
 *   6000-60FF  bank register (writes shift a 9-bit register)
 *   7F11-7F17  SN76489 PSG (mirrored)
 *   8000-FFFF  banked window into the 68000 bus
 */
static MD_NOINLINE uint8_t z80_rd_slow(uint16_t addr)
{
    if (addr >= 0x8000) {
        uint32_t off = ((uint32_t)(g_md.z80_bank & 0x1FF) << 15) | (uint32_t)(addr & 0x7FFF);
        return (off < g_md.rom_size) ? g_md.rom[off] : 0xFF;
    }
    if (addr < 0x6000)
        return md_ym2612_read_port((uint8_t)(addr & 3));
    return 0xFF;
}

static MD_ALWAYS_INLINE uint8_t z80_rd(uint16_t addr)
{
    if (addr < 0x4000)
        return g_md.zram[addr & 0x1FFF];
    return z80_rd_slow(addr);
}

static MD_NOINLINE void z80_wr_slow(uint16_t addr, uint8_t val)
{
    if (addr < 0x6000) {
        md_ym2612_write_port((uint8_t)(addr & 3), val);
        return;
    }
    if (addr < 0x8000) {
        if ((addr & 0xFF00) == 0x6000) {
            g_md.z80_bank = (uint16_t)(((g_md.z80_bank >> 1) | ((val & 1u) << 8)) & 0x1FF);
        } else if ((addr & 0xFFF9) == 0x7F11) {
            md_psg_write(val);
        }
        return;
    }
    {
        uint32_t dst = ((uint32_t)(g_md.z80_bank & 0x1FF) << 15) | (uint32_t)(addr & 0x7FFF);
        md_write8(dst, val);
    }
}

static MD_ALWAYS_INLINE void z80_wr(uint16_t addr, uint8_t val)
{
    if (addr < 0x4000) {
        g_md.zram[addr & 0x1FFF] = val;
        return;
    }
    z80_wr_slow(addr, val);
}

static MD_ALWAYS_INLINE uint16_t z80_bc(void) { return (uint16_t)((z80.b << 8) | z80.c); }
static MD_ALWAYS_INLINE uint16_t z80_de(void) { return (uint16_t)((z80.d << 8) | z80.e); }
static MD_ALWAYS_INLINE uint16_t z80_hl(void) { return (uint16_t)((z80.h << 8) | z80.l); }
static MD_ALWAYS_INLINE void z80_set_bc(uint16_t v)
{
    z80.b = (uint8_t)(v >> 8);
    z80.c = (uint8_t)v;
}
static MD_ALWAYS_INLINE void z80_set_de(uint16_t v)
{
    z80.d = (uint8_t)(v >> 8);
    z80.e = (uint8_t)v;
}
static MD_ALWAYS_INLINE void z80_set_hl(uint16_t v)
{
    z80.h = (uint8_t)(v >> 8);
    z80.l = (uint8_t)v;
}

static MD_ALWAYS_INLINE uint16_t z80_get_hl16(int prefix)
{
    if (prefix == 0xDD)
        return z80.ix;
    if (prefix == 0xFD)
        return z80.iy;
    return z80_hl();
}

static MD_ALWAYS_INLINE void z80_set_hl16(int prefix, uint16_t v)
{
    if (prefix == 0xDD)
        z80.ix = v;
    else if (prefix == 0xFD)
        z80.iy = v;
    else
        z80_set_hl(v);
}

static MD_ALWAYS_INLINE uint16_t z80_get_rp(int prefix, int p)
{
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

static MD_ALWAYS_INLINE void z80_set_rp(int prefix, int p, uint16_t v)
{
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

static MD_ALWAYS_INLINE uint8_t *z80_reg8_ptr(int r)
{
    switch (r) {
        case 0:
            return &z80.b;
        case 1:
            return &z80.c;
        case 2:
            return &z80.d;
        case 3:
            return &z80.e;
        case 4:
            return &z80.h;
        case 5:
            return &z80.l;
        case 7:
            return &z80.a;
        default:
            return NULL;
    }
}

static MD_ALWAYS_INLINE uint8_t z80_fetch8(void)
{
    return z80_rd(z80.pc++);
}

static MD_ALWAYS_INLINE uint16_t z80_fetch16(void)
{
    uint8_t lo = z80_fetch8();
    uint8_t hi = z80_fetch8();
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static MD_ALWAYS_INLINE void z80_push16(uint16_t v)
{
    z80.sp -= 2;
    z80_wr(z80.sp, (uint8_t)v);
    z80_wr((uint16_t)(z80.sp + 1), (uint8_t)(v >> 8));
}

static MD_ALWAYS_INLINE uint16_t z80_pop16(void)
{
    uint16_t v = (uint16_t)(z80_rd(z80.sp) | ((uint16_t)z80_rd((uint16_t)(z80.sp + 1)) << 8));
    z80.sp += 2;
    return v;
}

static MD_ALWAYS_INLINE int z80_cond(int cc)
{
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

static uint8_t z80_add_a(uint8_t val, int carry)
{
    unsigned a = z80.a;
    unsigned t = a + (unsigned)val + (unsigned)carry;
    uint8_t r = (uint8_t)t;
    uint8_t f = z80_szx[r];

    if (((a & 0x0F) + ((unsigned)val & 0x0F) + (unsigned)carry) > 0x0F)
        f |= ZF_H;
    if (t > 0xFF)
        f |= ZF_C;
    if ((~(a ^ val) & (a ^ r)) & 0x80)
        f |= ZF_P;
    z80.f = f;
    return r;
}

static uint8_t z80_sub_a(uint8_t val, int carry, int store)
{
    int a = z80.a;
    int t = a - (int)val - carry;
    uint8_t r = (uint8_t)t;
    uint8_t f = (uint8_t)(z80_szx[r] | ZF_N);

    if (((a & 0x0F) - ((int)val & 0x0F) - carry) < 0)
        f |= ZF_H;
    if (t < 0)
        f |= ZF_C;
    if (((a ^ val) & (a ^ r)) & 0x80)
        f |= ZF_P;
    z80.f = f;
    return store ? r : (uint8_t)a;
}

static uint8_t z80_alu(int op, uint8_t val)
{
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
            r = (uint8_t)(z80.a & val);
            z80.f = (uint8_t)(z80_szx[r] | ZF_H | (z80_parity[r] ? ZF_P : 0));
            return r;
        case 5: /* XOR */
            r = (uint8_t)(z80.a ^ val);
            z80.f = (uint8_t)(z80_szx[r] | (z80_parity[r] ? ZF_P : 0));
            return r;
        case 6: /* OR */
            r = (uint8_t)(z80.a | val);
            z80.f = (uint8_t)(z80_szx[r] | (z80_parity[r] ? ZF_P : 0));
            return r;
        default: /* CP */
            return z80_sub_a(val, 0, 0);
    }
}

static uint8_t z80_inc8_val(uint8_t v)
{
    uint8_t r = (uint8_t)(v + 1);
    z80.f = (uint8_t)((z80.f & ZF_C) | z80_szx[r] | (((v & 0x0F) == 0x0F) ? ZF_H : 0) |
                      (v == 0x7F ? ZF_P : 0));
    return r;
}

static uint8_t z80_dec8_val(uint8_t v)
{
    uint8_t r = (uint8_t)(v - 1);
    z80.f = (uint8_t)((z80.f & ZF_C) | z80_szx[r] | (((v & 0x0F) == 0) ? ZF_H : 0) |
                      ZF_N | (v == 0x80 ? ZF_P : 0));
    return r;
}

static uint8_t z80_rot_cb(int cy, uint8_t v)
{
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
    z80.f = (uint8_t)(z80_szx[r] | (z80_parity[r] ? ZF_P : 0) | c);
    return r;
}

static void z80_add_hl16(int prefix, uint16_t b)
{
    uint16_t a = z80_get_hl16(prefix);
    uint32_t t = (uint32_t)a + (uint32_t)b;
    uint16_t r = (uint16_t)t;

    z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | ((r >> 8) & (ZF_Y | ZF_X)) |
                      (t > 0xFFFF ? ZF_C : 0) | (((a ^ b ^ r) & 0x1000) ? ZF_H : 0));
    z80_set_hl16(prefix, r);
}

static void z80_adc_hl(uint16_t b)
{
    uint32_t a = z80_hl();
    uint32_t c = (z80.f & ZF_C) ? 1u : 0u;
    uint32_t t = a + b + c;
    uint16_t r = (uint16_t)t;
    uint8_t f = (uint8_t)(((r >> 8) & (ZF_S | ZF_Y | ZF_X)) | (r ? 0 : ZF_Z));

    if ((a ^ b ^ r) & 0x1000)
        f |= ZF_H;
    if (~(a ^ b) & (a ^ r) & 0x8000)
        f |= ZF_P;
    if (t > 0xFFFF)
        f |= ZF_C;
    z80.f = f;
    z80_set_hl(r);
}

static void z80_sbc_hl(uint16_t b)
{
    int32_t a = z80_hl();
    int32_t c = (z80.f & ZF_C) ? 1 : 0;
    int32_t t = a - (int32_t)b - c;
    uint16_t r = (uint16_t)t;
    uint8_t f = (uint8_t)(((r >> 8) & (ZF_S | ZF_Y | ZF_X)) | (r ? 0 : ZF_Z) | ZF_N);

    if ((a ^ b ^ r) & 0x1000)
        f |= ZF_H;
    if ((a ^ b) & (a ^ r) & 0x8000)
        f |= ZF_P;
    if (t < 0)
        f |= ZF_C;
    z80.f = f;
    z80_set_hl(r);
}

static void z80_daa(void)
{
    uint8_t a = z80.a;
    uint8_t corr = 0;
    uint8_t c = (uint8_t)(z80.f & ZF_C);

    if ((z80.f & ZF_H) || ((a & 0x0F) > 9))
        corr |= 0x06;
    if (c || (a > 0x99)) {
        corr |= 0x60;
        c = ZF_C;
    }
    if (z80.f & ZF_N)
        a = (uint8_t)(a - corr);
    else
        a = (uint8_t)(a + corr);
    z80.a = a;
    z80.f = (uint8_t)(z80_szx[a] | (z80_parity[a] ? ZF_P : 0) | (z80.f & ZF_N) | c);
}

static MD_ALWAYS_INLINE uint16_t z80_ea_indexed(int prefix)
{
    int8_t d = (int8_t)z80_fetch8();
    return (uint16_t)(z80_get_hl16(prefix) + (int)d);
}

static MD_ALWAYS_INLINE int z80_exec(int prefix, uint8_t op)
{
    int x = op >> 6;
    int y = (op >> 3) & 7;
    int z = op & 7;
    int p = y >> 1;
    int q = y & 1;

    if (op == 0xCB) {
        uint16_t ea = 0;
        uint8_t cb, v;
        int cy, cz, cx, is_mem;

        if (prefix) {
            ea = z80_ea_indexed(prefix);
            cb = z80_fetch8();
            is_mem = 1;
        } else {
            cb = z80_fetch8();
            is_mem = ((cb & 7) == 6);
            if (is_mem)
                ea = z80_hl();
        }
        cy = (cb >> 3) & 7;
        cz = cb & 7;
        cx = cb >> 6;
        v = is_mem ? z80_rd(ea) : *z80_reg8_ptr(cz);

        if (cx == 1) {
            uint8_t f = (uint8_t)((z80.f & ZF_C) | ZF_H | (v & (ZF_Y | ZF_X)));
            if (cy == 7 && (v & 0x80))
                f |= ZF_S;
            if (!(v & (1u << cy)))
                f |= (uint8_t)(ZF_Z | ZF_P);
            z80.f = f;
            return is_mem ? (prefix ? 20 : 12) : 8;
        }
        if (cx == 0)
            v = z80_rot_cb(cy, v);
        else if (cx == 2)
            v = (uint8_t)(v & ~(1u << cy));
        else
            v = (uint8_t)(v | (1u << cy));
        if (is_mem) {
            z80_wr(ea, v);
            return prefix ? 23 : 15;
        }
        *z80_reg8_ptr(cz) = v;
        return 8;
    }

    if (x == 0) {
        switch (z) {
            case 0:
                if (y == 0)
                    return 4;
                if (y == 1) {
                    uint8_t t = z80.a;
                    z80.a = z80.a2;
                    z80.a2 = t;
                    t = z80.f;
                    z80.f = z80.f2;
                    z80.f2 = t;
                    return 4;
                }
                if (y == 2) {
                    int8_t d = (int8_t)z80_fetch8();
                    if (--z80.b) {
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
                    if (p == 2)
                        z80_set_hl16(prefix, nn);
                    else
                        z80_set_rp(prefix, p, nn);
                    return 10;
                }
                z80_add_hl16(prefix, z80_get_rp(prefix, p));
                return 11;
            case 2:
                if (p == 0) {
                    if (!q)
                        z80_wr(z80_bc(), z80.a);
                    else
                        z80.a = z80_rd(z80_bc());
                    return 7;
                }
                if (p == 1) {
                    if (!q)
                        z80_wr(z80_de(), z80.a);
                    else
                        z80.a = z80_rd(z80_de());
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
                    if (!q)
                        z80_wr(nn, z80.a);
                    else
                        z80.a = z80_rd(nn);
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
                    uint8_t *rp = z80_reg8_ptr(y);
                    if (z == 4)
                        *rp = z80_inc8_val(*rp);
                    else
                        *rp = z80_dec8_val(*rp);
                    return 4;
                }
            case 6:
                if (y == 6) {
                    uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
                    uint8_t n = z80_fetch8();
                    z80_wr(ea, n);
                    return prefix ? 19 : 10;
                }
                *z80_reg8_ptr(y) = z80_fetch8();
                return 7;
            default:
                switch (y) {
                    case 0: {
                        uint8_t c = (uint8_t)(z80.a >> 7);
                        z80.a = (uint8_t)((z80.a << 1) | c);
                        z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                        break;
                    }
                    case 1: {
                        uint8_t c = (uint8_t)(z80.a & 1);
                        z80.a = (uint8_t)((z80.a >> 1) | (c << 7));
                        z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                        break;
                    }
                    case 2: {
                        uint8_t c = (uint8_t)(z80.a >> 7);
                        z80.a = (uint8_t)((z80.a << 1) | ((z80.f & ZF_C) ? 1 : 0));
                        z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                        break;
                    }
                    case 3: {
                        uint8_t c = (uint8_t)(z80.a & 1);
                        z80.a = (uint8_t)((z80.a >> 1) | ((z80.f & ZF_C) ? 0x80 : 0));
                        z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                        break;
                    }
                    case 4:
                        z80_daa();
                        break;
                    case 5:
                        z80.a = (uint8_t)~z80.a;
                        z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P | ZF_C)) |
                                          (z80.a & (ZF_Y | ZF_X)) | ZF_H | ZF_N);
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
        *z80_reg8_ptr(y) = *z80_reg8_ptr(z);
        return 4;
    }

    if (x == 2) {
        if (z == 6) {
            uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
            z80.a = z80_alu(y, z80_rd(ea));
            return prefix ? 19 : 7;
        }
        z80.a = z80_alu(y, *z80_reg8_ptr(z));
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
                    t = z80.b;
                    z80.b = z80.b2;
                    z80.b2 = t;
                    t = z80.c;
                    z80.c = z80.c2;
                    z80.c2 = t;
                    t = z80.d;
                    z80.d = z80.d2;
                    z80.d2 = t;
                    t = z80.e;
                    z80.e = z80.e2;
                    z80.e2 = t;
                    t = z80.h;
                    z80.h = z80.h2;
                    z80.h2 = t;
                    t = z80.l;
                    z80.l = z80.l2;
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
                    z80.a = (uint8_t)(v >> 8);
                    z80.f = (uint8_t)v;
                    return 10;
                }
                default:
                    z80.sp = z80_get_hl16(prefix);
                    return 6;
            }
        case 2: {
            uint16_t nn = z80_fetch16();
            if (z80_cond(y))
                z80.pc = nn;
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
                z80.a = 0xFF;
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
                uint8_t t = z80.d;
                z80.d = z80.h;
                z80.h = t;
                t = z80.e;
                z80.e = z80.l;
                z80.l = t;
                return 4;
            }
            if (y == 6) {
                z80.iff1 = z80.iff2 = 0;
                return 4;
            }
            z80.iff1 = z80.iff2 = 1;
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
                if (p == 3)
                    v = (uint16_t)(((uint16_t)z80.a << 8) | z80.f);
                else
                    v = z80_get_rp(prefix, p);
                z80_push16(v);
                return 11;
            }
        case 6:
            z80.a = z80_alu(y, z80_fetch8());
            return 7;
        default:
            z80_push16(z80.pc);
            z80.pc = (uint16_t)(y * 8);
            return 11;
    }
}

static MD_NOINLINE int z80_exec_ed(void)
{
    uint8_t ed = z80_fetch8();
    int x = ed >> 6;
    int y = (ed >> 3) & 7;
    int z = ed & 7;

    if (x == 1) {
        switch (z) {
            case 0: /* IN r,(C) */
            case 1: /* OUT (C),r */
                return 12;
            case 2:
                if (y & 1)
                    z80_adc_hl(z80_get_rp(0, y >> 1));
                else
                    z80_sbc_hl(z80_get_rp(0, y >> 1));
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
                uint8_t v = z80.a;
                z80.a = 0;
                z80.a = z80_sub_a(v, 0, 1);
                return 8;
            }
            case 5:
                z80.pc = z80_pop16();
                z80.iff1 = z80.iff2;
                return 14;
            case 6:
                if (y == 2 || y == 6)
                    z80.im = 1;
                else if (y == 3 || y == 7)
                    z80.im = 2;
                else
                    z80.im = 0;
                return 8;
            default:
                switch (y) {
                    case 0:
                        z80.i = z80.a;
                        return 9;
                    case 1:
                        z80.r = z80.a;
                        return 9;
                    case 2:
                    case 3: {
                        uint8_t v = (y == 2) ? z80.i : z80.r;
                        z80.a = v;
                        z80.f = (uint8_t)((z80.f & ZF_C) | z80_szx[v] | (z80.iff2 ? ZF_P : 0));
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
            if (bc)
                z80.f |= ZF_P;
            else
                z80.f &= (uint8_t)~ZF_P;
            if (repeat && bc && !(z80.f & ZF_Z)) {
                z80.pc -= 2;
                return 21;
            }
            return 16;
        }
    }
    return 8;
}

static MD_ALWAYS_INLINE int z80_step(void)
{
    uint8_t op = z80_fetch8();
    int prefix = 0;

    while ((op == 0xDD) || (op == 0xFD)) {
        prefix = op;
        op = z80_fetch8();
    }
    if (op == 0xED)
        return z80_exec_ed();
    return z80_exec(prefix, op);
}

static void z80_reset_cpu(void)
{
    memset(&z80, 0, sizeof(z80));
    z80.sp = 0xFFFF;
    z80.f = ZF_Z;
}

/* Fast-forward common Z80 wait/delay loops while preserving their timing. */
static int z80_fast_delay(int *leftp)
{
    int left = *leftp;
    uint16_t pc = z80.pc;
    int taken, k;

    if ((left <= 0) || z80.halted)
        return 0;
    if ((z80_rd(pc) != 0x10) || (z80_rd((uint16_t)(pc + 1)) != 0xFE))
        return 0;

    taken = (z80.b == 0) ? 255 : ((int)z80.b - 1);
    if ((taken > 0) && (left >= 13)) {
        k = left / 13;
        if (k > taken)
            k = taken;
        z80.b = (uint8_t)(z80.b - k);
        left -= k * 13;
        if ((z80.b == 1) && (left >= 8)) {
            z80.b = 0;
            z80.pc = (uint16_t)(pc + 2);
            left -= 8;
        }
        *leftp = left;
        return 1;
    }
    if ((z80.b == 1) && (left >= 8)) {
        z80.b = 0;
        z80.pc = (uint16_t)(pc + 2);
        *leftp = left - 8;
        return 1;
    }
    return 0;
}

static int z80_fast_poll(int *leftp)
{
    int left = *leftp;
    uint16_t pc = z80.pc;
    uint8_t b0, test, br;
    uint16_t addr, target;
    int ldlen, ldcyc, is_and, cc, brlen, cyc_taken, cyc_not, cyc_iter;
    int olda, oldf, k, taken;
    uint8_t v;
    uint8_t nf;

    if ((left <= 0) || z80.halted)
        return 0;

    b0 = z80_rd(pc);
    if (b0 == 0x7E) {
        ldlen = 1;
        ldcyc = 7;
        addr = z80_hl();
    } else if (b0 == 0x1A) {
        ldlen = 1;
        ldcyc = 7;
        addr = z80_de();
    } else if (b0 == 0x3A) {
        ldlen = 3;
        ldcyc = 13;
        addr = (uint16_t)(z80_rd((uint16_t)(pc + 1)) | ((uint16_t)z80_rd((uint16_t)(pc + 2)) << 8));
    } else {
        return 0;
    }

    test = z80_rd((uint16_t)(pc + ldlen));
    if (test == 0xB7)
        is_and = 0;
    else if (test == 0xA7)
        is_and = 1;
    else
        return 0;

    br = z80_rd((uint16_t)(pc + ldlen + 1));
    if ((br & 0xC7) == 0xC2) {
        cc = (br >> 3) & 7;
        brlen = 3;
        cyc_taken = 10;
        cyc_not = 10;
        target = (uint16_t)(z80_rd((uint16_t)(pc + ldlen + 2)) |
                            ((uint16_t)z80_rd((uint16_t)(pc + ldlen + 3)) << 8));
        if (target != pc)
            return 0;
    } else if ((br & 0xE7) == 0x20) {
        int8_t d = (int8_t)z80_rd((uint16_t)(pc + ldlen + 2));
        cc = (br >> 3) & 3;
        brlen = 2;
        cyc_taken = 12;
        cyc_not = 7;
        target = (uint16_t)(pc + ldlen + 1 + brlen + (int)d);
        if (target != pc)
            return 0;
    } else {
        return 0;
    }

    v = z80_rd(addr);
    nf = (uint8_t)(z80_szx[v] | (z80_parity[v] ? ZF_P : 0) | (is_and ? ZF_H : 0));
    olda = z80.a;
    oldf = z80.f;
    z80.a = v;
    z80.f = nf;
    taken = z80_cond(cc);

    if (!taken) {
        cyc_iter = ldcyc + 4 + cyc_not;
        if (left >= cyc_iter) {
            z80.pc = (uint16_t)(pc + ldlen + 1 + brlen);
            *leftp = left - cyc_iter;
            return 1;
        }
        z80.a = (uint8_t)olda;
        z80.f = (uint8_t)oldf;
        return 0;
    }

    cyc_iter = ldcyc + 4 + cyc_taken;
    k = left / cyc_iter;
    if (k <= 0) {
        z80.a = (uint8_t)olda;
        z80.f = (uint8_t)oldf;
        return 0;
    }
    *leftp = left - k * cyc_iter;
    return 1;
}

static MD_NOINLINE void z80_run_cycles(int cycles)
{
    int left = cycles;

    if ((left <= 0) || z80.halted)
        return;
    (void)z80_fast_delay(&left);
    (void)z80_fast_poll(&left);
    while ((left > 0) && !z80.halted)
        left -= z80_step();
}

/* -------------------------------------------------------------------------- */
/* YM2612                                                                     */
/* -------------------------------------------------------------------------- */

/* Slot order in registers is S1, S3, S2, S4 (in that order). */
#define SLOT1 0
#define SLOT2 2
#define SLOT3 1
#define SLOT4 3

typedef struct
{
    uint8_t mul;     /* 0..15 (0 = 0.5x) */
    uint8_t dt;      /* 0..7 */
    uint16_t tl;     /* total level in envelope units (reg << 3) */
    uint8_t ar_rate; /* 0 or 32 + 2*reg */
    uint8_t d1r_rate;
    uint8_t d2r_rate;
    uint8_t rr_rate;  /* 34 + 4*reg */
    uint8_t ksr_bits; /* 3 - (AR reg >> 6) */
    uint8_t ksr;      /* key-scaled rate offset */
    uint16_t sl;      /* sustain level in envelope units */
    uint16_t volume;  /* envelope level 0..1023 */
    uint16_t vol_out; /* volume + tl */
    uint16_t gain;    /* cached gain_tab[vol_out], 0 when silent */
    uint8_t state;    /* 0 off, 1 release, 2 sustain, 3 decay, 4 attack */
    uint8_t key;
    uint32_t phase;
    uint32_t incr;
    uint32_t eg_pack[4]; /* [0]=rr, [1]=d2r, [2]=d1r, [3]=ar */
} YMSlot;

typedef struct
{
    YMSlot slot[4];
    uint8_t fnum_lo, fnum_hi;
    uint8_t kcode;
    uint8_t fb, algo;
    uint8_t pan; /* bit0 = right, bit1 = left */
    int32_t fb_hist[2];
    int32_t op1_prev;
    int32_t mem;
} YMChannel;

typedef struct
{
    YMChannel ch[6];
    uint8_t addr[2];
    uint8_t dac_enable;
    uint8_t dac_data;
    int32_t dac_prev;
    uint8_t status;
} YM2612;

static YM2612 ym;
static int16_t ym_sin_tab[1024];
static uint16_t ym_gain_tab[YM_ENV_QUIET];
static uint32_t ym_eg_cnt;
static int ym_eg_prescale;

/* Envelope generator tables (from MAME / PicoDrive YM2612 core). */
#define PACK(a0, a1, a2, a3, a4, a5, a6, a7) \
    ((uint32_t)((a7) << 21 | (a6) << 18 | (a5) << 15 | (a4) << 12 | (a3) << 9 | (a2) << 6 | (a1) << 3 | (a0)))

static const uint32_t ym_eg_inc_pack[19] = {
    PACK(0, 1, 0, 1, 0, 1, 0, 1), PACK(0, 1, 0, 1, 1, 1, 0, 1),
    PACK(0, 1, 1, 1, 0, 1, 1, 1), PACK(0, 1, 1, 1, 1, 1, 1, 1),
    PACK(1, 1, 1, 1, 1, 1, 1, 1), PACK(1, 1, 1, 2, 1, 1, 1, 2),
    PACK(1, 2, 1, 2, 1, 2, 1, 2), PACK(1, 2, 2, 2, 1, 2, 2, 2),
    PACK(2, 2, 2, 2, 2, 2, 2, 2), PACK(2, 2, 2, 3, 2, 2, 2, 3),
    PACK(2, 3, 2, 3, 2, 3, 2, 3), PACK(2, 3, 3, 3, 2, 3, 3, 3),
    PACK(3, 3, 3, 3, 3, 3, 3, 3), PACK(3, 3, 3, 4, 3, 3, 3, 4),
    PACK(3, 4, 3, 4, 3, 4, 3, 4), PACK(3, 4, 4, 4, 3, 4, 4, 4),
    PACK(4, 4, 4, 4, 4, 4, 4, 4), PACK(5, 5, 5, 5, 5, 5, 5, 5),
    PACK(0, 0, 0, 0, 0, 0, 0, 0)};

static const uint8_t ym_eg_rate_select[128] = {
    18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18,
    18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18,
    18, 18, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3,
    0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3,
    0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3,
    4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16};

static const uint8_t ym_eg_rate_shift[128] = {
    11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
    11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
    11, 11, 11, 11, 10, 10, 10, 10, 9, 9, 9, 9, 8, 8, 8, 8,
    7, 7, 7, 7, 6, 6, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4,
    3, 3, 3, 3, 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

/* Sustain levels in envelope units (0.125 dB). */
static const uint16_t ym_sl_table[16] = {
    0, 32, 64, 96, 128, 160, 192, 224,
    256, 288, 320, 352, 384, 416, 448, 992};

static const int8_t ym_dt_tab[4][32] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2,
     2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8},
    {1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5,
     5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16},
    {2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7,
     8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22}};

static const uint8_t ym_opn_fktable[16] = {
    0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 3, 3, 3, 3, 3, 3};

static uint32_t ym_rate_pack(int idx)
{
    int sh = ym_eg_rate_shift[idx];
    int sel = ym_eg_rate_select[idx];
    return ym_eg_inc_pack[sel] | ((uint32_t)sh << 24);
}

static void ym_update_slot_rates(YMSlot *s)
{
    int ar_ksr = (int)s->ar_rate + (int)s->ksr;

    if (ar_ksr < 94)
        s->eg_pack[3] = ym_rate_pack(ar_ksr);
    else
        s->eg_pack[3] = 0;

    s->eg_pack[2] = ym_rate_pack((int)s->d1r_rate + (int)s->ksr);
    s->eg_pack[1] = ym_rate_pack((int)s->d2r_rate + (int)s->ksr);
    s->eg_pack[0] = ym_rate_pack((int)s->rr_rate + (int)s->ksr);
}

static uint32_t ym_phase_inc(const YMSlot *s, int fn, int blk, int kcode)
{
    int dt = (int)ym_dt_tab[s->dt & 3][kcode];
    int32_t inc;
    uint32_t mul;

    if (s->dt & 4)
        dt = -dt;

    inc = (int32_t)(((fn << 1) << blk) >> 2);
    inc += dt;
    inc &= (1 << 17) - 1;

    mul = (s->mul == 0) ? 1u : ((uint32_t)s->mul * 2u);
    inc = (int32_t)(((uint32_t)inc * mul) >> 1);
    inc &= (1 << 20) - 1;
    return ((uint32_t)inc) << 12;
}

static void ym_update_channel(YMChannel *ch)
{
    int fn = ((int)(ch->fnum_hi & 7) << 8) | (int)ch->fnum_lo;
    int blk = (ch->fnum_hi >> 3) & 7;
    int kcode = (blk << 2) | (int)ym_opn_fktable[fn >> 7];
    int s;

    ch->kcode = (uint8_t)kcode;
    for (s = 0; s < 4; s++) {
        YMSlot *sl = &ch->slot[s];
        int ksr = kcode >> sl->ksr_bits;

        sl->incr = ym_phase_inc(sl, fn, blk, kcode);
        sl->ksr = (uint8_t)ksr;
        ym_update_slot_rates(sl);
    }
}

static MD_ALWAYS_INLINE void ym_update_gain(YMSlot *s)
{
    s->gain = (s->vol_out < YM_ENV_QUIET) ? ym_gain_tab[s->vol_out] : 0;
}

static void ym_slot_keyon(YMSlot *s)
{
    if (s->key)
        return;

    s->key = 1;
    s->phase = 0;
    s->state = (s->sl == 0) ? 2 : 3;
    if (((int)s->ar_rate + (int)s->ksr) < 94) {
        if (s->volume > 0)
            s->state = 4;
    } else {
        s->volume = 0;
    }
    s->vol_out = (uint16_t)(s->volume + s->tl);
    ym_update_gain(s);
}

static void ym_slot_keyoff(YMSlot *s)
{
    if (!s->key)
        return;

    s->key = 0;
    if (s->state > 1)
        s->state = 1;
    s->vol_out = (uint16_t)(s->volume + s->tl);
    ym_update_gain(s);
}

static void ym_eg_tick_slot(YMSlot *s, uint32_t eg_cnt)
{
    uint32_t pack, shift;
    int inc_index, inc_val, volume;

    if (s->state == 0)
        return;

    pack = s->eg_pack[(s->state - 1) & 3];
    shift = pack >> 24;
    if (eg_cnt & ((1u << shift) - 1))
        return;

    inc_index = (int)((pack >> (((eg_cnt >> shift) & 7) * 3)) & 7);
    inc_val = (1 << inc_index) >> 1;
    volume = s->volume;

    switch (s->state) {
        case 4: /* attack */
            volume += (~volume * inc_val) >> 4;
            if (volume <= 0) {
                volume = 0;
                s->state = (s->sl == 0) ? 2 : 3;
            }
            break;
        case 3: /* decay */
            volume += inc_val;
            if (volume >= (int)s->sl) {
                volume = (int)s->sl;
                s->state = 2;
            }
            break;
        case 2: /* sustain */
            volume += inc_val;
            if (volume >= 1023)
                volume = 1023;
            break;
        case 1: /* release */
            volume += inc_val;
            if (volume >= 1023) {
                volume = 1023;
                s->state = 0;
            }
            break;
        default:
            break;
    }

    s->volume = (uint16_t)volume;
    s->vol_out = (uint16_t)(volume + s->tl);
    ym_update_gain(s);
}

static void ym_eg_tick_all(uint32_t eg_cnt)
{
    int c, s;

    for (c = 0; c < 6; c++)
        for (s = 0; s < 4; s++)
            ym_eg_tick_slot(&ym.ch[c].slot[s], eg_cnt);
}

static void ym_reset(void)
{
    int c, s;

    memset(&ym, 0, sizeof(ym));
    ym_eg_cnt = 0;
    ym_eg_prescale = 0;
    ym.dac_data = 0x80;

    for (c = 0; c < 6; c++) {
        YMChannel *ch = &ym.ch[c];
        ch->pan = 3;
        for (s = 0; s < 4; s++) {
            YMSlot *sl = &ch->slot[s];
            sl->state = 0;
            sl->volume = 1023;
            sl->vol_out = 1023;
            sl->rr_rate = 34;
            sl->ksr_bits = 3;
        }
        ym_update_channel(ch);
    }
}

static MD_ALWAYS_INLINE int32_t ym_op(YMSlot *s, int32_t mod)
{
    uint32_t phase = s->phase + s->incr;
    uint32_t idx;

    s->phase = phase;
    if (!s->gain)
        return 0;

    idx = (phase + ((uint32_t)mod << 21)) >> 22;
    return ((int32_t)ym_sin_tab[idx & 1023] * (int32_t)s->gain) >> 16;
}

static MD_ALWAYS_INLINE int32_t ym_channel_sample(YMChannel *ch)
{
    YMSlot *s1 = &ch->slot[SLOT1];
    YMSlot *s2 = &ch->slot[SLOT2];
    YMSlot *s3 = &ch->slot[SLOT3];
    YMSlot *s4 = &ch->slot[SLOT4];
    int32_t prev_op1 = ch->op1_prev;
    int32_t fb_mod = 0;
    int32_t o1, smp = 0;

    if (ch->fb) {
        int32_t sum = ch->fb_hist[0] + ch->fb_hist[1];
        fb_mod = (sum * (1 << ch->fb)) >> 9;
    }

    o1 = ym_op(s1, fb_mod);
    ch->fb_hist[1] = ch->fb_hist[0];
    ch->fb_hist[0] = o1;
    ch->op1_prev = o1;

    switch (ch->algo & 7) {
        case 0: {
            int32_t m2 = ch->mem;
            ch->mem = ym_op(s2, prev_op1);
            {
                int32_t c2 = ym_op(s3, m2);
                smp = ym_op(s4, c2);
            }
            break;
        }
        case 1: {
            int32_t m2 = ch->mem;
            ch->mem = prev_op1 + ym_op(s2, 0);
            {
                int32_t c2 = ym_op(s3, m2);
                smp = ym_op(s4, c2);
            }
            break;
        }
        case 2: {
            int32_t m2 = ch->mem;
            int32_t c2 = prev_op1;
            ch->mem = ym_op(s2, 0);
            c2 += ym_op(s3, m2);
            smp = ym_op(s4, c2);
            break;
        }
        case 3: {
            int32_t c2 = ch->mem;
            ch->mem = ym_op(s2, prev_op1);
            c2 += ym_op(s3, 0);
            smp = ym_op(s4, c2);
            break;
        }
        case 4: {
            int32_t c2 = ym_op(s3, 0);
            smp = ym_op(s2, prev_op1);
            smp += ym_op(s4, c2);
            break;
        }
        case 5: {
            int32_t m2 = ch->mem;
            ch->mem = prev_op1;
            smp = ym_op(s3, m2);
            smp += ym_op(s2, prev_op1);
            smp += ym_op(s4, prev_op1);
            break;
        }
        case 6:
            smp = ym_op(s3, 0);
            smp += ym_op(s2, prev_op1);
            smp += ym_op(s4, 0);
            break;
        default:
            smp = prev_op1;
            smp += ym_op(s3, 0);
            smp += ym_op(s2, 0);
            smp += ym_op(s4, 0);
            break;
    }

    return smp;
}

static void ym_get_sample(int *out_l, int *out_r)
{
    int l = 0, r = 0;
    int c;

    for (c = 0; c < 6; c++) {
        YMChannel *ch = &ym.ch[c];
        int32_t smp;

        if (c == 5 && ym.dac_enable)
            continue;

        if ((ch->slot[0].state | ch->slot[1].state | ch->slot[2].state | ch->slot[3].state) == 0)
            continue;

        smp = ym_channel_sample(ch);
        if (smp > 8191)
            smp = 8191;
        else if (smp < -8192)
            smp = -8192;

        if (ch->pan == 3) {
            l += (int)smp;
            r += (int)smp;
        } else {
            if (ch->pan & 2)
                l += (int)smp;
            if (ch->pan & 1)
                r += (int)smp;
        }
    }

    /* The YM2612 DAC output is always mixed (routed by channel 6 pan); bit 7
     * of register 0x2B only disables the channel 6 FM output. */
    {
        int32_t cur = ((int32_t)ym.dac_data - 128) << 6;
        int32_t dac = (cur + ym.dac_prev) >> 1;
        ym.dac_prev = cur;
        if (ym.ch[5].pan & 2)
            l += (int)dac;
        if (ym.ch[5].pan & 1)
            r += (int)dac;
    }

    *out_l = l;
    *out_r = r;
}

static void ym_write_reg(int c, int reg, uint8_t val)
{
    YMChannel *ch;

    if (c < 0 || c >= 6)
        return;
    ch = &ym.ch[c];

    if (reg >= 0x30 && reg <= 0x9F) {
        int slot = (reg >> 2) & 3;
        int high = reg & 0xF0;
        YMSlot *s = &ch->slot[slot];

        switch (high) {
            case 0x30:
                s->dt = (uint8_t)((val >> 4) & 7);
                s->mul = (uint8_t)(val & 0x0F);
                ym_update_channel(ch);
                break;
            case 0x40:
                s->tl = (uint16_t)((val & 0x7F) << 3);
                s->vol_out = (uint16_t)(s->volume + s->tl);
                ym_update_gain(s);
                break;
            case 0x50:
                s->ar_rate = (uint8_t)((val & 0x1F) ? (32 + ((val & 0x1F) * 2)) : 0);
                s->ksr_bits = (uint8_t)(3 - (val >> 6));
                ym_update_channel(ch);
                break;
            case 0x60:
                s->d1r_rate = (uint8_t)((val & 0x1F) ? (32 + ((val & 0x1F) * 2)) : 0);
                ym_update_slot_rates(s);
                break;
            case 0x70:
                s->d2r_rate = (uint8_t)((val & 0x1F) ? (32 + ((val & 0x1F) * 2)) : 0);
                ym_update_slot_rates(s);
                break;
            case 0x80:
                s->sl = ym_sl_table[(val >> 4) & 0x0F];
                if (s->state == 3 && s->volume >= s->sl)
                    s->state = 2;
                s->rr_rate = (uint8_t)(34 + ((val & 0x0F) * 4));
                ym_update_slot_rates(s);
                break;
            default:
                break;
        }
        return;
    }

    if (reg == 0x28) {
        int kc = val & 3;
        if (kc == 3)
            return;
        if (val & 4)
            kc += 3;
        if (kc >= 6)
            return;
        if (val & 0x10)
            ym_slot_keyon(&ym.ch[kc].slot[SLOT1]);
        else
            ym_slot_keyoff(&ym.ch[kc].slot[SLOT1]);
        if (val & 0x20)
            ym_slot_keyon(&ym.ch[kc].slot[SLOT2]);
        else
            ym_slot_keyoff(&ym.ch[kc].slot[SLOT2]);
        if (val & 0x40)
            ym_slot_keyon(&ym.ch[kc].slot[SLOT3]);
        else
            ym_slot_keyoff(&ym.ch[kc].slot[SLOT3]);
        if (val & 0x80)
            ym_slot_keyon(&ym.ch[kc].slot[SLOT4]);
        else
            ym_slot_keyoff(&ym.ch[kc].slot[SLOT4]);
        return;
    }
    if (reg == 0x2A) {
        ym.dac_data = val;
        return;
    }
    if (reg == 0x2B) {
        ym.dac_enable = (val & 0x80) ? 1 : 0;
        return;
    }
    if (reg >= 0xA0 && reg <= 0xA2) {
        ch->fnum_lo = val;
        ym_update_channel(ch);
        return;
    }
    if (reg >= 0xA4 && reg <= 0xA6) {
        ch->fnum_hi = (uint8_t)(val & 0x3F);
        ym_update_channel(ch);
        return;
    }
    if (reg >= 0xB0 && reg <= 0xB2) {
        ch->algo = (uint8_t)(val & 7);
        ch->fb = (uint8_t)((val >> 3) & 7);
        return;
    }
    if (reg >= 0xB4 && reg <= 0xB6) {
        ch->pan = (uint8_t)((val >> 6) & 3);
        return;
    }
}

void md_ym2612_write_port(uint8_t port, uint8_t value)
{
    int p = (port >> 1) & 1;
    int a, lo, c;

    if ((port & 1) == 0) {
        ym.addr[p] = value;
        return;
    }

    a = ym.addr[p];
    lo = a & 3;
    if (lo == 3)
        return;
    c = lo + (p ? 3 : 0);
    if (c >= 6)
        return;
    ym_write_reg(c, a, value);
}

uint8_t md_ym2612_read_port(uint8_t port)
{
    (void)port;
    return ym.status;
}

/* -------------------------------------------------------------------------- */
/* SN76489 PSG                                                                */
/* -------------------------------------------------------------------------- */

typedef struct
{
    uint16_t tone[3];
    uint8_t vol[4];
    uint8_t latch;
    uint8_t noise_ctl;
    int tone_cnt[3];
    int noise_cnt;
    int tone_period[3];
    int noise_period;
    uint8_t tone_out[3];
    uint8_t noise_out;
    uint16_t lfsr;
    int16_t lvl[4];
} PSG;

static PSG psg;
static uint32_t psg_acc;

/* Bipolar equivalent of the SN76489 2 dB/step attenuation table (peak ~2304). */
static const int16_t psg_vol[16] = {
    2304, 1829, 1452, 1152, 914, 726, 576, 457,
    363, 288, 229, 181, 144, 114, 91, 0};

static MD_NOINLINE void psg_update_noise_period(void)
{
    int rate = psg.noise_ctl & 3;
    if (rate == 3) {
        int t = psg.tone[2] ? (int)psg.tone[2] : 1024;
        psg.noise_period = t * 2;
    } else {
        psg.noise_period = 32 << rate;
    }
}

static void psg_reset(void)
{
    int i;

    memset(&psg, 0, sizeof(psg));
    for (i = 0; i < 4; i++)
        psg.vol[i] = 15;
    for (i = 0; i < 3; i++)
        psg.tone_period[i] = 1024;
    psg.noise_period = 32;
    psg.lfsr = 0x8000;
    psg_acc = 0;
}

static MD_NOINLINE void psg_set_level(int ch)
{
    int v = psg_vol[psg.vol[ch] & 15];
    int high = (ch < 3) ? psg.tone_out[ch] : psg.noise_out;
    psg.lvl[ch] = (int16_t)(high ? v : -v);
}

static void psg_write_reg(int r, uint8_t val)
{
    if (r == 0 || r == 2 || r == 4) {
        int ch = r >> 1;
        psg.tone[ch] = (uint16_t)((psg.tone[ch] & 0x3F0) | (val & 0x0F));
        psg.tone_period[ch] = psg.tone[ch] ? (int)psg.tone[ch] : 1024;
        if (ch == 2)
            psg_update_noise_period();
    } else if (r == 6) {
        psg.noise_ctl = (uint8_t)(val & 0x07);
        psg_update_noise_period();
        psg.lfsr = 0x8000;
        psg.noise_out = 0;
        psg.noise_cnt = 0;
        psg_set_level(3);
    } else {
        psg.vol[r >> 1] = (uint8_t)(val & 0x0F);
        psg_set_level(r >> 1);
    }
}

void md_psg_write(uint8_t val)
{
    if (val & 0x80) {
        psg.latch = (uint8_t)((val >> 4) & 7);
        psg_write_reg(psg.latch, (uint8_t)(val & 0x0F));
    } else {
        int r = psg.latch;
        if (r == 0 || r == 2 || r == 4) {
            int ch = r >> 1;
            psg.tone[ch] = (uint16_t)((psg.tone[ch] & 0x00F) | ((uint16_t)(val & 0x3F) << 4));
            psg.tone_period[ch] = psg.tone[ch] ? (int)psg.tone[ch] : 1024;
            if (ch == 2)
                psg_update_noise_period();
        } else if (r == 6) {
            psg_write_reg(6, (uint8_t)(val & 0x0F));
        } else {
            int ch = r >> 1;
            psg.vol[ch] = (uint8_t)(val & 0x0F);
            psg_set_level(ch);
        }
    }
}

static MD_ALWAYS_INLINE void psg_tick(void)
{
    int i;

    for (i = 0; i < 3; i++) {
        if (--psg.tone_cnt[i] <= 0) {
            psg.tone_cnt[i] = psg.tone_period[i];
            psg.tone_out[i] ^= 1;
            psg.lvl[i] = (int16_t)-psg.lvl[i];
        }
    }

    if (--psg.noise_cnt <= 0) {
        int out = psg.lfsr & 1;
        psg.noise_cnt = psg.noise_period;
        if ((uint8_t)out != psg.noise_out) {
            int v = psg_vol[psg.vol[3] & 15];
            psg.noise_out = (uint8_t)out;
            psg.lvl[3] = (int16_t)(out ? v : -v);
        }
        psg.lfsr = (uint16_t)(psg.lfsr >> 1);
        if (out)
            psg.lfsr ^= (psg.noise_ctl & 4) ? 0x9000 : 0x8000;
    }
}

static MD_ALWAYS_INLINE int psg_sample(void)
{
    return (int)psg.lvl[0] + (int)psg.lvl[1] + (int)psg.lvl[2] + (int)psg.lvl[3];
}

/* -------------------------------------------------------------------------- */
/* Tables, chip clocking and resampler                                        */
/* -------------------------------------------------------------------------- */

static int sound_tables_ready;

static void sound_init_tables(void)
{
    int i;
    int64_t re, im;

    if (sound_tables_ready)
        return;

    for (i = 0; i < 256; i++) {
        uint8_t x = (uint8_t)i;
        uint8_t p;
        x ^= x >> 4;
        x ^= x >> 2;
        x ^= x >> 1;
        p = (uint8_t)(x & 1);
        z80_parity[i] = p;
        z80_szx[i] = (uint8_t)((i & (ZF_S | ZF_Y | ZF_X)) | (i ? 0 : ZF_Z));
    }
    z80_tables_ready = 1;

    /* Generate a 1024-entry sine table using fixed-point rotation. */
    re = 1LL << 30;
    im = 0;
    for (i = 0; i < 1024; i++) {
        int64_t nre, nim;
        ym_sin_tab[i] = (int16_t)((im * 32767LL) >> 30);
        nre = (re * 1073721611LL - im * 6588356LL) >> 30;
        nim = (re * 6588356LL + im * 1073721611LL) >> 30;
        re = nre;
        im = nim;
    }

    /* 0.125 dB per step attenuation table. */
    ym_gain_tab[0] = 16384;
    for (i = 1; i < YM_ENV_QUIET; i++)
        ym_gain_tab[i] = (uint16_t)((ym_gain_tab[i - 1] * 64600) >> 16);

    sound_tables_ready = 1;
}

static int16_t out_prev_l, out_prev_r, out_next_l, out_next_r;
static int have_out_sample;
static int32_t out_frac;
static int z80_run_this_call;
static int z80_early_mode;

#define CHIP_FIFO_SIZE 256
static int16_t chip_fifo[CHIP_FIFO_SIZE * 2];
static int chip_fifo_head;
static int chip_fifo_tail;
static int chip_fifo_count;
static int early_samples_this_frame;

static void chip_sample(int16_t *out_l, int16_t *out_r)
{
    int yl, yr, pl;
    uint32_t cyc;

    z80_acc += Z80_CLOCK;
    cyc = z80_acc / YM_SAMPLE_RATE;
    z80_acc -= cyc * YM_SAMPLE_RATE;
    if (z80_run_this_call || z80_early_mode)
        z80_run_cycles((int)cyc);

    ym_eg_prescale++;
    if (ym_eg_prescale >= 3) {
        ym_eg_prescale = 0;
        ym_eg_cnt++;
        if (ym_eg_cnt >= 4096)
            ym_eg_cnt = 1;
        ym_eg_tick_all(ym_eg_cnt);
    }

    ym_get_sample(&yl, &yr);

    psg_acc += Z80_CLOCK;
    if (psg_acc >= YM_SAMPLE_RATE * 16u) {
        do {
            psg_acc -= YM_SAMPLE_RATE * 16u;
            psg_tick();
        } while (psg_acc >= YM_SAMPLE_RATE * 16u);
    }
    pl = psg_sample();

    yl += pl;
    yr += pl;
    if (yl > 32767)
        yl = 32767;
    else if (yl < -32768)
        yl = -32768;
    if (yr > 32767)
        yr = 32767;
    else if (yr < -32768)
        yr = -32768;
    *out_l = (int16_t)yl;
    *out_r = (int16_t)yr;
}

void md_sound_reset(void)
{
    sound_init_tables();
    z80_run_this_call = 0;
    z80_early_mode = 0;
    z80_reset_cpu();
    ym_reset();
    psg_reset();
    z80_acc = 0;
    out_prev_l = out_prev_r = 0;
    out_next_l = out_next_r = 0;
    have_out_sample = 0;
    out_frac = 0;
    chip_fifo_head = chip_fifo_tail = chip_fifo_count = 0;
    early_samples_this_frame = 0;
}

static void chip_fifo_push(int16_t l, int16_t r)
{
    if (chip_fifo_count >= CHIP_FIFO_SIZE)
        return;
    chip_fifo[chip_fifo_tail * 2] = l;
    chip_fifo[chip_fifo_tail * 2 + 1] = r;
    chip_fifo_tail = (chip_fifo_tail + 1) & (CHIP_FIFO_SIZE - 1);
    chip_fifo_count++;
}

static MD_ALWAYS_INLINE void next_chip_sample(int16_t *l, int16_t *r)
{
    if (chip_fifo_count > 0) {
        *l = chip_fifo[chip_fifo_head * 2];
        *r = chip_fifo[chip_fifo_head * 2 + 1];
        chip_fifo_head = (chip_fifo_head + 1) & (CHIP_FIFO_SIZE - 1);
        chip_fifo_count--;
        return;
    }
    chip_sample(l, r);
}

void md_sound_begin_frame(void)
{
    early_samples_this_frame = 0;
}

/* The 68k releases the Z80 bus while polling Z80 RAM handshake flags. Give the
 * Z80 (and the sample timeline) a small slice of progress on each release so
 * those tight loops do not lose a whole emulated frame. */
void md_sound_z80_early(void)
{
    int16_t l, r;

    if (!sound_tables_ready || !g_md.z80_reset || z80.halted)
        return;
    if (early_samples_this_frame >= 128 || chip_fifo_count >= CHIP_FIFO_SIZE)
        return;
    z80_early_mode = 1;
    chip_sample(&l, &r);
    z80_early_mode = 0;
    chip_fifo_push(l, r);
    early_samples_this_frame++;
}

void md_sound_z80_reset(void)
{
    sound_init_tables();
    z80_reset_cpu();
    ym_reset();
}

void md_sound_generate(int16_t *out, int frames)
{
    int i;

    if (!sound_tables_ready)
        sound_init_tables();

    /* A brief bus request during the 68k frame must not starve the Z80 for
     * the whole sound chunk. Run it unless reset is asserted or the 68k held
     * the bus for the whole frame. */
    z80_run_this_call = (g_md.z80_reset && (!g_md.z80_bus_req || g_md.z80_bus_released)) ? 1 : 0;
    g_md.z80_bus_released = 0;

    if (!have_out_sample) {
        next_chip_sample(&out_prev_l, &out_prev_r);
        next_chip_sample(&out_next_l, &out_next_r);
        have_out_sample = 1;
        out_frac = 0;
    }

    for (i = 0; i < frames; i++) {
        int32_t dl, dr, il, ir;

        dl = (int32_t)out_next_l - (int32_t)out_prev_l;
        dr = (int32_t)out_next_r - (int32_t)out_prev_r;
        il = (int32_t)out_prev_l + ((dl * (out_frac >> 4)) >> 12);
        ir = (int32_t)out_prev_r + ((dr * (out_frac >> 4)) >> 12);
        out[i * 2] = (int16_t)il;
        out[i * 2 + 1] = (int16_t)ir;

        out_frac += (int32_t)RESAMPLE_STEP_Q16;
        while (out_frac >= 65536) {
            out_frac -= 65536;
            out_prev_l = out_next_l;
            out_prev_r = out_next_r;
            next_chip_sample(&out_next_l, &out_next_r);
        }
    }
}
