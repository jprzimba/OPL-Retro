#include "md.h"
#include "md_sound.h"
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Constants                                                                  */
/* -------------------------------------------------------------------------- */

/* NTSC Mega Drive clocks.
 * FM/PSG/DAC are synthesized at half the YM2612 native rate (26.6 kHz) to
 * keep the PS2 EE within its 60 FPS frame budget; Z80 cycle timing stays exact. */
#define Z80_CLOCK       3579545u
#define YM_SAMPLE_RATE  53267u
#define CHIP_RATE       26633u
#define OUT_SAMPLE_RATE 48000u

#define Z80_CHIP_BASE (Z80_CLOCK / CHIP_RATE)
#define Z80_CHIP_FRAC (Z80_CLOCK % CHIP_RATE)
#define PSG_CHIP_RATE (CHIP_RATE * 16u)
#define PSG_CHIP_BASE (Z80_CLOCK / PSG_CHIP_RATE)
#define PSG_CHIP_FRAC (Z80_CLOCK % PSG_CHIP_RATE)

/* Chip sample -> 48 kHz output resampler step in Q16. */
#define RESAMPLE_STEP_Q16 ((((uint64_t)CHIP_RATE) << 16) / OUT_SAMPLE_RATE)

/* YM2612 envelope attenuation (0.125 dB per unit). */
#define YM_ENV_QUIET 832

#if defined(__GNUC__)
#define MD_ALWAYS_INLINE __attribute__((always_inline)) inline
#define MD_NOINLINE      __attribute__((noinline))
#elif defined(_MSC_VER)
#define MD_ALWAYS_INLINE __forceinline
#define MD_NOINLINE      __declspec(noinline)
#else
#define MD_ALWAYS_INLINE inline
#define MD_NOINLINE
#endif

/* Split large Z80 handlers out of the main dispatch loop on the PS2 EE to
 * keep the emulator's hot instruction footprint small; on the host the same
 * helpers inline back for maximum interpreter speed. */
#if defined(__mips__)
#define MD_Z80_SPLIT MD_NOINLINE
#else
#define MD_Z80_SPLIT MD_ALWAYS_INLINE
#endif

/* -------------------------------------------------------------------------- */
/* Z80 CPU                                                                    */
/* -------------------------------------------------------------------------- */

static uint32_t z80_acc;
static int z80_cycle_carry;
static int z80_after_ei_grace;
static int z80_fast_irq_block;

typedef struct
{
    uint8_t a, f, b, c, d, e, h, l;
    uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
    uint16_t ix, iy, sp, pc;
    uint8_t i, r, iff1, iff2, im;
    uint8_t irq_pending, after_ei;
    int halted;
} Z80;

static Z80 z80;
static uint8_t z80_parity[256];
static uint8_t z80_szx[256];
static int z80_tables_ready;
static uint8_t ym_status;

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

        if ((g_md.mapper_ssf2 || (!g_md.rom_mask && (g_md.rom != NULL))) && (off < 0x400000u)) {
            const uint8_t *p = g_md.rom_seg_ptr[(off >> 16) & 0x3F];

            if (p != NULL)
                return p[off & 0xFFFF];
            return md_read8(off);
        }
        if (off >= 0xE00000u)
            return g_md.ram[off & 0xFFFFu];
        return (off < g_md.rom_size) ? g_md.rom[off] : 0xFF;
    }
    if (addr < 0x6000)
        return ym_status;
    return 0xFF;
}

static MD_NOINLINE uint8_t z80_rd(uint16_t addr)
{
    if (addr < 0x4000)
        return g_md.zram[addr & 0x1FFF];
    return z80_rd_slow(addr);
}

static MD_NOINLINE uint8_t z80_fetch8(void)
{
    uint16_t pc = z80.pc;

    z80.pc = (uint16_t)(pc + 1);
    if (pc < 0x4000)
        return g_md.zram[pc & 0x1FFF];
    return z80_rd_slow(pc);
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

static MD_NOINLINE void z80_wr(uint16_t addr, uint8_t val)
{
    if (addr < 0x4000) {
        g_md.zram[addr & 0x1FFF] = val;
        return;
    }
    z80_wr_slow(addr, val);
}

static MD_NOINLINE uint8_t z80_rd_hi(uint16_t addr)
{
    if ((g_md.mapper_ssf2 || (!g_md.rom_mask && (g_md.rom != NULL))) && (addr >= 0x8000)) {
        uint32_t off = ((uint32_t)(g_md.z80_bank & 0x1FF) << 15) | (uint32_t)(addr & 0x7FFF);
        const uint8_t *p = g_md.rom_seg_ptr[(off >> 16) & 0x3F];

        if (p != NULL)
            return p[off & 0xFFFF];
        return md_read8(off);
    }
    return z80_rd_slow(addr);
}

static MD_NOINLINE void z80_wr_hi(uint16_t addr, uint8_t val)
{
    if (addr < 0x6000) {
        md_ym2612_write_port((uint8_t)(addr & 3), val);
        return;
    }
    z80_wr_slow(addr, val);
}

static MD_Z80_SPLIT uint8_t z80_rd_fast(uint16_t addr)
{
    if (addr < 0x4000)
        return g_md.zram[addr & 0x1FFF];
    return z80_rd_hi(addr);
}

static MD_Z80_SPLIT void z80_wr_fast(uint16_t addr, uint8_t val)
{
    if (addr < 0x4000) {
        g_md.zram[addr & 0x1FFF] = val;
        return;
    }
    if ((addr & 0xFF00) == 0x6000) {
        g_md.z80_bank = (uint16_t)(((g_md.z80_bank >> 1) | ((val & 1u) << 8)) & 0x1FF);
        return;
    }
    z80_wr_hi(addr, val);
}

static MD_Z80_SPLIT uint8_t z80_code_byte(uint16_t addr)
{
    if (addr < 0x4000)
        return g_md.zram[addr & 0x1FFF];
    return z80_rd(addr);
}

static MD_Z80_SPLIT uint8_t z80_fetch8_fast(void)
{
    uint16_t pc = z80.pc;

    z80.pc = (uint16_t)(pc + 1);
    if (pc < 0x4000)
        return g_md.zram[pc & 0x1FFF];
    return z80_rd_slow(pc);
}

static MD_NOINLINE uint16_t z80_fetch16(void);

static MD_NOINLINE uint16_t z80_fetch16_fast(void)
{
    uint16_t pc = z80.pc;

    if (pc < 0x3FFEu) {
        z80.pc = (uint16_t)(pc + 2);
        return (uint16_t)(g_md.zram[pc & 0x1FFF] | ((uint16_t)g_md.zram[(pc + 1) & 0x1FFF] << 8));
    }
    return z80_fetch16();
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

/* DD/FD prefix substitutes IXH/IXL or IYH/IYL for register operands H/L
 * (except in indexed memory forms, where H/L stay the regular registers). */
static MD_ALWAYS_INLINE uint8_t z80_get_reg8(int prefix, int r)
{
    if (prefix == 0xDD) {
        if (r == 4)
            return (uint8_t)(z80.ix >> 8);
        if (r == 5)
            return (uint8_t)z80.ix;
    } else if (prefix == 0xFD) {
        if (r == 4)
            return (uint8_t)(z80.iy >> 8);
        if (r == 5)
            return (uint8_t)z80.iy;
    }
    return *z80_reg8_ptr(r);
}

static MD_ALWAYS_INLINE void z80_set_reg8(int prefix, int r, uint8_t v)
{
    if (prefix == 0xDD) {
        if (r == 4) {
            z80.ix = (uint16_t)((z80.ix & 0x00FFu) | ((uint16_t)v << 8));
            return;
        }
        if (r == 5) {
            z80.ix = (uint16_t)((z80.ix & 0xFF00u) | v);
            return;
        }
    } else if (prefix == 0xFD) {
        if (r == 4) {
            z80.iy = (uint16_t)((z80.iy & 0x00FFu) | ((uint16_t)v << 8));
            return;
        }
        if (r == 5) {
            z80.iy = (uint16_t)((z80.iy & 0xFF00u) | v);
            return;
        }
    }
    *z80_reg8_ptr(r) = v;
}

static MD_NOINLINE uint16_t z80_fetch16(void)
{
    uint8_t lo = z80_fetch8();
    uint8_t hi = z80_fetch8();
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

static MD_ALWAYS_INLINE void z80_push16(uint16_t v)
{
    uint16_t sp = (uint16_t)(z80.sp - 2u);

    z80.sp = sp;
    if (sp < 0x3FFEu) {
        uint32_t off = sp & 0x1FFFu;

        g_md.zram[off] = (uint8_t)v;
        g_md.zram[off + 1u] = (uint8_t)(v >> 8);
    } else {
        z80_wr(sp, (uint8_t)v);
        z80_wr((uint16_t)(sp + 1u), (uint8_t)(v >> 8));
    }
}

static MD_ALWAYS_INLINE uint16_t z80_pop16(void)
{
    uint16_t sp = z80.sp;
    uint16_t v;

    if (sp < 0x3FFEu) {
        uint32_t off = sp & 0x1FFFu;

        v = (uint16_t)(g_md.zram[off] | ((uint16_t)g_md.zram[off + 1u] << 8));
    } else {
        v = (uint16_t)(z80_rd(sp) | ((uint16_t)z80_rd((uint16_t)(sp + 1u)) << 8));
    }
    z80.sp = (uint16_t)(sp + 2u);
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

static MD_ALWAYS_INLINE uint8_t z80_inc8_val(uint8_t v)
{
    uint8_t r = (uint8_t)(v + 1);
    z80.f = (uint8_t)((z80.f & ZF_C) | z80_szx[r] | (((v & 0x0F) == 0x0F) ? ZF_H : 0) |
                      (v == 0x7F ? ZF_P : 0));
    return r;
}

static MD_ALWAYS_INLINE uint8_t z80_dec8_val(uint8_t v)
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
    int8_t d = (int8_t)z80_fetch8_fast();
    return (uint16_t)(z80_get_hl16(prefix) + (int)d);
}

static MD_ALWAYS_INLINE uint8_t z80_add_fast(uint8_t val)
{
    unsigned a = z80.a;
    unsigned t = a + (unsigned)val;
    uint8_t r = (uint8_t)t;
    uint8_t f = z80_szx[r];

    if (((a & 0x0F) + ((unsigned)val & 0x0F)) > 0x0F)
        f |= ZF_H;
    if (t > 0xFF)
        f |= ZF_C;
    if ((~(a ^ val) & (a ^ r)) & 0x80)
        f |= ZF_P;
    z80.f = f;
    return r;
}

static MD_ALWAYS_INLINE uint8_t z80_and_fast(uint8_t val)
{
    uint8_t r = (uint8_t)(z80.a & val);
    z80.f = (uint8_t)(z80_szx[r] | ZF_H | (z80_parity[r] ? ZF_P : 0));
    return r;
}

static MD_ALWAYS_INLINE uint8_t z80_or_fast(uint8_t val)
{
    uint8_t r = (uint8_t)(z80.a | val);
    z80.f = (uint8_t)(z80_szx[r] | (z80_parity[r] ? ZF_P : 0));
    return r;
}

static MD_NOINLINE int z80_exec_generic(int prefix, uint8_t op)
{
    int x = op >> 6;
    int y = (op >> 3) & 7;
    int z = op & 7;
    int p = y >> 1;
    int q = y & 1;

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
                    uint8_t v = z80_get_reg8(prefix, y);
                    v = (z == 4) ? z80_inc8_val(v) : z80_dec8_val(v);
                    z80_set_reg8(prefix, y, v);
                    return 4;
                }
            case 6:
                if (y == 6) {
                    uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
                    uint8_t n = z80_fetch8();
                    z80_wr(ea, n);
                    return prefix ? 19 : 10;
                }
                z80_set_reg8(prefix, y, z80_fetch8());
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
        z80_set_reg8(prefix, y, z80_get_reg8(prefix, z));
        return 4;
    }

    if (x == 2) {
        if (z == 6) {
            uint16_t ea = prefix ? z80_ea_indexed(prefix) : z80_hl();
            z80.a = z80_alu(y, z80_rd(ea));
            return prefix ? 19 : 7;
        }
        z80.a = z80_alu(y, z80_get_reg8(prefix, z));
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
            z80.after_ei = 1;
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

static MD_NOINLINE int z80_cond_jr(int base, int budget)
{
    uint8_t br;

    if (budget <= base)
        return base;
    br = z80_code_byte(z80.pc);
    if ((br & 0xE7) == 0x20) {
        int8_t d = (int8_t)z80_code_byte((uint16_t)(z80.pc + 1));
        int taken = z80_cond((br >> 3) & 3);

        z80.pc = (uint16_t)(z80.pc + 2);
        if (taken) {
            z80.pc = (uint16_t)(z80.pc + (int)d);
            return base + 12;
        }
        return base + 7;
    }
    if (br == 0x18) {
        int8_t d = (int8_t)z80_code_byte((uint16_t)(z80.pc + 1));

        z80.pc = (uint16_t)(z80.pc + 2 + (int)d);
        return base + 12;
    }
    return base;
}

static MD_NOINLINE int z80_fast_di_push_ret(uint16_t pc, int budget);
static MD_NOINLINE int z80_fast_push_check_ret(uint16_t pc, int budget);

/* After an OR/AND-style flag update, fold the very common following
 * conditional call or short branch into the same dispatch when it fits in
 * the current Z80 slice. */
static MD_Z80_SPLIT int z80_fast_after_or(int base, int budget)
{
    uint8_t nx;

    if ((budget <= base) || z80_after_ei_grace)
        return base;
    nx = z80_code_byte(z80.pc);
    if ((nx & 0xC7u) == 0xC4u) { /* CALL cc,nn */
        uint16_t nn;

        z80.pc = (uint16_t)(z80.pc + 1);
        nn = z80_fetch16_fast();
        if (z80_cond((nx >> 3) & 7)) {
            z80_push16(z80.pc);
            z80.pc = nn;
            return base + 17;
        }
        return base + 10;
    }
    if (nx == 0xCDu) { /* CALL nn */
        uint16_t nn;
        uint16_t retpc;

        z80.pc = (uint16_t)(z80.pc + 1);
        nn = z80_fetch16_fast();
        retpc = z80.pc;
        if ((budget > base + 17) && (z80_code_byte(nn) == 0xC9u)) {
            uint16_t sp = (uint16_t)(z80.sp - 2u);

            if (sp < 0x3FFEu) {
                uint32_t off = sp & 0x1FFFu;

                g_md.zram[off] = (uint8_t)retpc;
                g_md.zram[off + 1u] = (uint8_t)(retpc >> 8);
            } else {
                z80_push16(retpc);
                (void)z80_pop16();
            }
            z80.pc = retpc;
            return base + 27;
        }
        z80_push16(retpc);
        z80.pc = nn;
        return base + 17;
    }
    if ((nx & 0xE7u) == 0x20u) { /* JR cc */
        int8_t d = (int8_t)z80_code_byte((uint16_t)(z80.pc + 1));
        int taken = z80_cond((nx >> 3) & 3);

        z80.pc = (uint16_t)(z80.pc + 2);
        if (taken) {
            z80.pc = (uint16_t)(z80.pc + (int)d);
            return base + 12;
        }
        return base + 7;
    }
    if (nx == 0x18u) { /* JR */
        int8_t d = (int8_t)z80_code_byte((uint16_t)(z80.pc + 1));

        z80.pc = (uint16_t)(z80.pc + 2 + (int)d);
        return base + 12;
    }
    if ((nx & 0xC7u) == 0xC2u) { /* JP cc,nn */
        z80.pc = (uint16_t)(z80.pc + 1);
        {
            uint16_t nn = z80_fetch16_fast();

            if (z80_cond((nx >> 3) & 7))
                z80.pc = nn;
        }
        return base + 10;
    }
    if (nx == 0xC3u) { /* JP nn */
        z80.pc = (uint16_t)(z80.pc + 1);
        z80.pc = z80_fetch16_fast();
        return base + 10;
    }
    if ((nx & 0xC7u) == 0xC0u) { /* RET cc */
        z80.pc = (uint16_t)(z80.pc + 1);
        if (z80_cond((nx >> 3) & 7)) {
            z80.pc = z80_pop16();
            return base + 11;
        }
        return base + 5;
    }
    if (nx == 0xC9u) { /* RET */
        z80.pc = (uint16_t)(z80.pc + 1);
        z80.pc = z80_pop16();
        return base + 10;
    }
    return base;
}

static MD_Z80_SPLIT int z80_exec_08(int budget)
{
    uint8_t t = z80.a;
    int cyc = 4;

    z80.a = z80.a2;
    z80.a2 = t;
    t = z80.f;
    z80.f = z80.f2;
    z80.f2 = t;
    if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x86)) {
        z80.pc = (uint16_t)(z80.pc + 1);
        z80.a = z80_add_fast(z80_rd_fast(z80_hl()));
        cyc += 7;
        if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x1F)) {
            uint8_t c;

            z80.pc = (uint16_t)(z80.pc + 1);
            c = (uint8_t)(z80.a & 1);
            z80.a = (uint8_t)((z80.a >> 1) | ((z80.f & ZF_C) ? 0x80 : 0));
            z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
            cyc += 4;
            if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x32)) {
                uint16_t nn;

                z80.pc = (uint16_t)(z80.pc + 1);
                nn = z80_fetch16_fast();
                z80_wr_fast(nn, z80.a);
                cyc += 13;
            }
        }
    }
    return cyc;
}

static MD_Z80_SPLIT int z80_exec_0F(int budget)
{
    uint8_t c = (uint8_t)(z80.a & 1);
    int cyc = 4;

    z80.a = (uint8_t)((z80.a >> 1) | (c << 7));
    z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
    if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x02)) {
        z80_wr_fast(z80_bc(), z80.a);
        z80.pc = (uint16_t)(z80.pc + 1);
        cyc += 7;
        while ((budget > cyc) && (z80_code_byte(z80.pc) == 0x0F)) {
            z80.pc = (uint16_t)(z80.pc + 1);
            c = (uint8_t)(z80.a & 1);
            z80.a = (uint8_t)((z80.a >> 1) | (c << 7));
            z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
            cyc += 4;
            if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x02)) {
                z80_wr_fast(z80_bc(), z80.a);
                z80.pc = (uint16_t)(z80.pc + 1);
                cyc += 7;
            } else {
                break;
            }
        }
    }
    return cyc;
}

static MD_Z80_SPLIT int z80_exec_10(int budget)
{
    int8_t d = (int8_t)z80_fetch8_fast();

    if (d == -2) {
        int taken = (z80.b == 0) ? 255 : ((int)z80.b - 1);
        int orig_pc = (int)z80.pc - 2;

        if ((taken > 0) && (budget >= 13)) {
            int k = budget / 13;
            int cyc;

            if (k > taken)
                k = taken;
            z80.b = (uint8_t)((int)z80.b - k);
            cyc = k * 13;
            if ((k == taken) && ((budget - cyc) >= 8)) {
                z80.b = 0;
                z80.pc = (uint16_t)(orig_pc + 2);
                cyc += 8;
            } else {
                z80.pc = (uint16_t)orig_pc;
            }
            return cyc;
        }
        if (--z80.b) {
            z80.pc = (uint16_t)orig_pc;
            return 13;
        }
        return 8;
    }
    if (--z80.b) {
        z80.pc = (uint16_t)(z80.pc + (int)d);
        return 13;
    }
    return 8;
}

static MD_Z80_SPLIT int z80_exec_2A(int budget)
{
    uint16_t nn = z80_fetch16_fast();
    uint8_t lo = z80_rd_fast(nn);
    uint8_t hi = z80_rd_fast((uint16_t)(nn + 1));
    z80_set_hl((uint16_t)(lo | ((uint16_t)hi << 8)));
    if ((budget > 16) && (z80_code_byte(z80.pc) == 0x7C)) {
        z80.a = z80.h;
        z80.pc = (uint16_t)(z80.pc + 1);
        if (budget > 20) {
            uint8_t nx = z80_code_byte(z80.pc);

            if (nx == 0x07) {
                uint8_t c;

                z80.pc = (uint16_t)(z80.pc + 1);
                c = (uint8_t)(z80.a >> 7);
                z80.a = (uint8_t)((z80.a << 1) | c);
                z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                if ((budget > 24) && (z80_code_byte(z80.pc) == 0x02)) {
                    z80_wr_fast(z80_bc(), z80.a);
                    z80.pc = (uint16_t)(z80.pc + 1);
                    return 31;
                }
                return 24;
            }
            if (nx == 0xB5) {
                z80.pc = (uint16_t)(z80.pc + 1);
                z80.a = z80_or_fast(z80.l);
                return z80_cond_jr(24, budget);
            }
        }
        return 20;
    }
    return 16;
}

static MD_Z80_SPLIT int z80_exec_3A(int budget)
{
    uint16_t nn = z80_fetch16_fast();
    z80.a = z80_rd_fast(nn);
    if (budget > 13) {
        uint8_t nx = z80_code_byte(z80.pc);

        if ((nx == 0xB7) && !z80_after_ei_grace) { /* OR A */
            z80.pc = (uint16_t)(z80.pc + 1);
            z80.f = (uint8_t)(z80_szx[z80.a] | (z80_parity[z80.a] ? ZF_P : 0));
            return z80_fast_after_or(17, budget);
        }
        if ((nx & 0xC7u) == 0xC6u) { /* ALU A,n then branch */
            uint8_t imm;

            z80.pc = (uint16_t)(z80.pc + 1);
            imm = z80_code_byte(z80.pc);
            z80.pc = (uint16_t)(z80.pc + 1);
            z80.a = z80_alu((nx >> 3) & 7, imm);
            return z80_fast_after_or(20, budget);
        }
        if (nx == 0x47u) { /* LD B,A */
            z80.pc = (uint16_t)(z80.pc + 1);
            z80.b = z80.a;
            return 17;
        }
        if (nx == 0xB8u) { /* CP B then branch */
            (void)z80_sub_a(z80.b, 0, 0);
            z80.pc = (uint16_t)(z80.pc + 1);
            return z80_fast_after_or(17, budget);
        }
        if (nx == 0x02) {
            z80_wr_fast(z80_bc(), z80.a);
            z80.pc = (uint16_t)(z80.pc + 1);
            return 20;
        }
        if (nx == 0xFE) {
            uint8_t imm = z80_code_byte((uint16_t)(z80.pc + 1));

            z80.pc = (uint16_t)(z80.pc + 2);
            (void)z80_sub_a(imm, 0, 0);
            return z80_cond_jr(20, budget);
        }
    }
    return 13;
}

static MD_Z80_SPLIT int z80_exec_3D(int budget)
{
    uint16_t pc = (uint16_t)(z80.pc - 1);

    if ((z80_code_byte((uint16_t)(pc + 1)) == 0x20) &&
        (z80_code_byte((uint16_t)(pc + 2)) == 0xFD)) {
        uint8_t old_a = z80.a;
        int iters = old_a ? (int)old_a : 256;
        int total = 16 * iters - 5;

        if (budget >= total) {
            z80.a = 0;
            (void)z80_dec8_val(1);
            z80.pc = (uint16_t)(pc + 3);
            return total;
        }
        if (budget >= 16) {
            int k = budget >> 4;

            z80.a = z80_dec8_val((uint8_t)(old_a - (k - 1)));
            z80.pc = pc;
            return k << 4;
        }
    }
    z80.a = z80_dec8_val(z80.a);
    return 4;
}

static MD_Z80_SPLIT int z80_exec_3E(int budget)
{
    z80.a = z80_fetch8_fast();
    if (budget > 7) {
        if (z80_code_byte(z80.pc) == 0x32) {
            uint16_t nn;

            z80.pc = (uint16_t)(z80.pc + 1);
            nn = z80_fetch16_fast();
            z80_wr_fast(nn, z80.a);
            return 20;
        }
        if (z80_code_byte(z80.pc) == 0x12) {
            z80_wr_fast(z80_de(), z80.a);
            z80.pc = (uint16_t)(z80.pc + 1);
            if ((budget > 14) && (z80_code_byte(z80.pc) == 0x32)) {
                uint16_t nn;

                z80.pc = (uint16_t)(z80.pc + 1);
                nn = z80_fetch16_fast();
                z80_wr_fast(nn, z80.a);
                return 27;
            }
            return 14;
        }
        if (z80_code_byte(z80.pc) == 0x02) {
            z80_wr_fast(z80_bc(), z80.a);
            z80.pc = (uint16_t)(z80.pc + 1);
            return 14;
        }
    }
    return 7;
}

static MD_Z80_SPLIT int z80_exec_cb(int prefix, int budget)
{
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
    v = is_mem ? z80_rd_fast(ea) : *z80_reg8_ptr(cz);

    if (cx == 1) {
        uint8_t f = (uint8_t)((z80.f & ZF_C) | ZF_H | (v & (ZF_Y | ZF_X)));
        if (cy == 7 && (v & 0x80))
            f |= ZF_S;
        if (!(v & (1u << cy)))
            f |= (uint8_t)(ZF_Z | ZF_P);
        z80.f = f;
        return is_mem ? (prefix ? 20 : 12) : 8;
    }
    if ((!prefix) && (cx == 3) && (cy == 7) && (cz == 4)) {
        int cyc = 8;

        z80.h |= 0x80;
        if (budget > cyc) {
            uint8_t nx = z80_code_byte(z80.pc);

            if (nx == 0x7E) {
                z80.pc = (uint16_t)(z80.pc + 1);
                z80.a = z80_rd_fast(z80_hl());
                cyc += 7;
                if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x08)) {
                    uint8_t t;

                    z80.pc = (uint16_t)(z80.pc + 1);
                    t = z80.a;
                    z80.a = z80.a2;
                    z80.a2 = t;
                    t = z80.f;
                    z80.f = z80.f2;
                    z80.f2 = t;
                    cyc += 4;
                }
            } else if (nx == 0x3E) {
                uint8_t n = z80_code_byte((uint16_t)(z80.pc + 1));

                z80.a = n;
                z80.pc = (uint16_t)(z80.pc + 2);
                cyc += 7;
                if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x12)) {
                    z80.pc = (uint16_t)(z80.pc + 1);
                    z80_wr_fast(z80_de(), z80.a);
                    cyc += 7;
                    if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x32)) {
                        uint16_t nn;

                        z80.pc = (uint16_t)(z80.pc + 1);
                        nn = z80_fetch16_fast();
                        z80_wr_fast(nn, z80.a);
                        cyc += 13;
                    }
                }
            }
        }
        return cyc;
    }
    if (cx == 0)
        v = z80_rot_cb(cy, v);
    else if (cx == 2)
        v = (uint8_t)(v & ~(1u << cy));
    else
        v = (uint8_t)(v | (1u << cy));
    if (is_mem) {
        z80_wr_fast(ea, v);
        return prefix ? 23 : 15;
    }
    *z80_reg8_ptr(cz) = v;
    return 8;
}

static MD_Z80_SPLIT int z80_exec_prefix(int prefix, uint8_t op)
{
    int y = (op >> 3) & 7;

    if (((op & 0xC7) == 0x46) && (y != 6)) {
        uint16_t ea = z80_ea_indexed(prefix);
        uint8_t v = z80_rd_fast(ea);

        *z80_reg8_ptr(y) = v;
        return 19;
    }
    if (((op & 0xF8) == 0x70) && ((op & 7) != 6)) {
        uint16_t ea = z80_ea_indexed(prefix);

        z80_wr_fast(ea, *z80_reg8_ptr(op & 7));
        return 19;
    }

    return z80_exec_generic(prefix, op);
}

static MD_ALWAYS_INLINE int z80_exec(int prefix, uint8_t op, int budget)
{
    int y = (op >> 3) & 7;

    if (prefix == 0) {
        switch (op) {
            case 0x00:
                return 4;
            case 0x02:
                z80_wr_fast(z80_bc(), z80.a);
                return 7;
            case 0x07: {
                uint8_t c = (uint8_t)(z80.a >> 7);
                int cyc = 4;

                z80.a = (uint8_t)((z80.a << 1) | c);
                z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                if ((budget > cyc) && (z80_code_byte(z80.pc) == 0x02)) {
                    z80_wr_fast(z80_bc(), z80.a);
                    z80.pc = (uint16_t)(z80.pc + 1);
                    cyc += 7;
                }
                return cyc;
            }
            case 0x08:
                return z80_exec_08(budget);
            case 0x0F:
                return z80_exec_0F(budget);
            case 0x10:
                return z80_exec_10(budget);
            case 0x1B:
                z80_set_de((uint16_t)(z80_de() - 1));
                return 6;
            case 0xE6:
                z80.a = z80_and_fast(z80_fetch8_fast());
                return 7;
            case 0xF1: {
                uint16_t v = z80_pop16();

                z80.a = (uint8_t)(v >> 8);
                z80.f = (uint8_t)v;
                return 10;
            }
            case 0xF3: {
                if ((z80.pc < 0x3FC0u) && (z80_code_byte(z80.pc) == 0xF5u)) {
                    int cyc = z80_fast_di_push_ret((uint16_t)(z80.pc - 1), budget);

                    if (cyc)
                        return cyc;
                }
                z80.iff1 = 0;
                z80.iff2 = 0;
                return 4;
            }
            case 0xF5: {
                if ((z80.pc < 0x3FC0u) && (z80_code_byte(z80.pc) == 0xDDu)) {
                    int cyc = z80_fast_push_check_ret((uint16_t)(z80.pc - 1), budget);

                    if (cyc)
                        return cyc;
                }
                z80_push16((uint16_t)(((uint16_t)z80.a << 8) | z80.f));
                return 11;
            }
            case 0xFB:
                z80.iff1 = 1;
                z80.iff2 = 1;
                z80.after_ei = 1;
                return 4;
            case 0x0B:
                z80_set_bc((uint16_t)(z80_bc() - 1));
                return 6;
            case 0x13:
                z80_set_de((uint16_t)(z80_de() + 1));
                return 6;
            case 0x1A:
                z80.a = z80_rd_fast(z80_de());
                return 7;
            case 0x21:
                z80_set_hl(z80_fetch16_fast());
                return 10;
            case 0x30: {
                int8_t d = (int8_t)z80_fetch8_fast();

                if (!(z80.f & ZF_C)) {
                    z80.pc = (uint16_t)(z80.pc + (int)d);
                    return 12;
                }
                return 7;
            }
            case 0x36:
                z80_wr_fast(z80_hl(), z80_fetch8_fast());
                return 10;
            case 0x38: {
                int8_t d = (int8_t)z80_fetch8_fast();

                if (z80.f & ZF_C) {
                    z80.pc = (uint16_t)(z80.pc + (int)d);
                    return 12;
                }
                return 7;
            }
            case 0x46:
                z80.b = z80_rd_fast(z80_hl());
                return 7;
            case 0x4E:
                z80.c = z80_rd_fast(z80_hl());
                return 7;
            case 0x56:
                z80.d = z80_rd_fast(z80_hl());
                return 7;
            case 0x5E:
                z80.e = z80_rd_fast(z80_hl());
                return 7;
            case 0x70:
                z80_wr_fast(z80_hl(), z80.b);
                return 7;
            case 0x71:
                z80_wr_fast(z80_hl(), z80.c);
                return 7;
            case 0x72:
                z80_wr_fast(z80_hl(), z80.d);
                return 7;
            case 0x73:
                z80_wr_fast(z80_hl(), z80.e);
                return 7;
            case 0x77:
                z80_wr_fast(z80_hl(), z80.a);
                return 7;
            case 0x78: {
                uint8_t nx;

                z80.a = z80.b;
                if (!z80_after_ei_grace && (budget > 4)) {
                    nx = z80_code_byte(z80.pc);
                    if (nx == 0xB1u) {
                        z80.pc = (uint16_t)(z80.pc + 1);
                        z80.a = z80_or_fast(z80.c);
                        return z80_fast_after_or(8, budget);
                    }
                    if (nx == 0xB7u) {
                        z80.pc = (uint16_t)(z80.pc + 1);
                        z80.a = z80_or_fast(z80.a);
                        return z80_fast_after_or(8, budget);
                    }
                }
                return 4;
            }
            case 0x79:
                z80.a = z80.c;
                return 4;
            case 0x7A:
                z80.a = z80.d;
                return 4;
            case 0x7B:
                z80.a = z80.e;
                return 4;
            case 0x7D:
                z80.a = z80.l;
                return 4;
            case 0x47:
                z80.b = z80.a;
                return 4;
            case 0x4F:
                z80.c = z80.a;
                return 4;
            case 0x57:
                z80.d = z80.a;
                return 4;
            case 0x5F:
                z80.e = z80.a;
                return 4;
            case 0x67:
                z80.h = z80.a;
                return 4;
            case 0x6F:
                z80.l = z80.a;
                return 4;
            case 0x80:
                z80.a = z80_add_fast(z80.b);
                return 4;
            case 0x81:
                z80.a = z80_add_fast(z80.c);
                return 4;
            case 0x82:
                z80.a = z80_add_fast(z80.d);
                return 4;
            case 0x83:
                z80.a = z80_add_fast(z80.e);
                return 4;
            case 0xA0:
                z80.a = z80_and_fast(z80.b);
                return 4;
            case 0xA1:
                z80.a = z80_and_fast(z80.c);
                return 4;
            case 0xA6:
                z80.a = z80_and_fast(z80_rd_fast(z80_hl()));
                return 7;
            case 0xA7:
                z80.a = z80_and_fast(z80.a);
                return 4;
            case 0xB0:
                z80.a = z80_or_fast(z80.b);
                return 4;
            case 0xB1:
                z80.a = z80_or_fast(z80.c);
                return z80_fast_after_or(4, budget);
            case 0xB2:
                z80.a = z80_or_fast(z80.d);
                return 4;
            case 0xB3:
                z80.a = z80_or_fast(z80.e);
                return 4;
            case 0xB4:
                z80.a = z80_or_fast(z80.h);
                return 4;
            case 0xC2: {
                uint16_t nn = z80_fetch16_fast();

                if (!(z80.f & ZF_Z))
                    z80.pc = nn;
                return 10;
            }
            case 0xC6: {
                z80.a = z80_add_fast(z80_fetch8_fast());
                if (!z80_after_ei_grace && (budget > 7) && (z80_code_byte(z80.pc) == 0x32)) {
                    uint16_t nn;

                    z80.pc = (uint16_t)(z80.pc + 1);
                    nn = z80_fetch16_fast();
                    z80_wr_fast(nn, z80.a);
                    return 20;
                }
                return 7;
            }
            case 0xFA: {
                uint16_t nn = z80_fetch16_fast();

                if (z80.f & ZF_S)
                    z80.pc = nn;
                return 10;
            }
            case 0x12:
                z80_wr_fast(z80_de(), z80.a);
                return 7;
            case 0x18: {
                int8_t d = (int8_t)z80_fetch8_fast();
                z80.pc = (uint16_t)(z80.pc + (int)d);
                return 12;
            }
            case 0x1F: {
                uint8_t c = (uint8_t)(z80.a & 1);

                z80.a = (uint8_t)((z80.a >> 1) | ((z80.f & ZF_C) ? 0x80 : 0));
                z80.f = (uint8_t)((z80.f & (ZF_S | ZF_Z | ZF_P)) | (z80.a & (ZF_Y | ZF_X)) | c);
                if ((budget > 4) && (z80_code_byte(z80.pc) == 0x32)) {
                    uint16_t nn;

                    z80.pc = (uint16_t)(z80.pc + 1);
                    nn = z80_fetch16_fast();
                    z80_wr_fast(nn, z80.a);
                    return 17;
                }
                return 4;
            }
            case 0x20: {
                int8_t d = (int8_t)z80_fetch8_fast();
                if (!(z80.f & ZF_Z)) {
                    z80.pc = (uint16_t)(z80.pc + (int)d);
                    return 12;
                }
                return 7;
            }
            case 0x22: {
                uint16_t nn = z80_fetch16_fast();
                uint16_t v = z80_hl();
                z80_wr_fast(nn, (uint8_t)v);
                z80_wr_fast((uint16_t)(nn + 1), (uint8_t)(v >> 8));
                return 16;
            }
            case 0x23:
                z80_set_hl((uint16_t)(z80_hl() + 1));
                return 6;
            case 0x28: {
                int8_t d = (int8_t)z80_fetch8_fast();
                if (z80.f & ZF_Z) {
                    z80.pc = (uint16_t)(z80.pc + (int)d);
                    return 12;
                }
                return 7;
            }
            case 0x2A:
                return z80_exec_2A(budget);
            case 0x32: {
                uint16_t nn = z80_fetch16_fast();
                z80_wr_fast(nn, z80.a);
                return 13;
            }
            case 0x3A:
                return z80_exec_3A(budget);
            case 0x3D:
                return z80_exec_3D(budget);
            case 0x3E:
                return z80_exec_3E(budget);
            case 0x7E:
                z80.a = z80_rd_fast(z80_hl());
                return 7;
            case 0x7C:
                z80.a = z80.h;
                return 4;
            case 0xD9: {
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
            case 0x86:
                z80.a = z80_add_fast(z80_rd_fast(z80_hl()));
                return 7;
            case 0xAF:
                z80.a = 0;
                z80.f = (uint8_t)(ZF_Z | ZF_P);
                if ((budget > 4) && (z80_code_byte(z80.pc) == 0x12)) {
                    z80_wr_fast(z80_de(), 0);
                    z80.pc = (uint16_t)(z80.pc + 1);
                    return 11;
                }
                return 4;
            case 0xB6:
                z80.a = z80_or_fast(z80_rd_fast(z80_hl()));
                return 7;
            case 0xB5:
                z80.a = z80_or_fast(z80.l);
                return z80_cond_jr(4, budget);
            case 0xB7:
                z80.f = (uint8_t)(z80_szx[z80.a] | (z80_parity[z80.a] ? ZF_P : 0));
                return z80_fast_after_or(4, budget);
            case 0xFE: {
                uint8_t imm = z80_fetch8_fast();

                (void)z80_sub_a(imm, 0, 0);
                return z80_cond_jr(7, budget);
            }
            case 0xC3:
                z80.pc = z80_fetch16_fast();
                return 10;
            case 0xCA: {
                uint16_t nn = z80_fetch16_fast();
                if (z80.f & ZF_Z)
                    z80.pc = nn;
                return 10;
            }
            case 0x2B:
                z80_set_hl((uint16_t)(z80_hl() - 1));
                return 6;
        }
    }

    if (prefix == 0 && (op & 0xC7) == 0x06 && y != 6) {
        z80_set_reg8(0, y, z80_fetch8_fast());
        return 7;
    }
    if (prefix == 0 && (op & 0xC0) == 0x40) {
        int src = op & 7;
        int dst = (op >> 3) & 7;

        if (op == 0x76) {
            z80.halted = 1;
            return 4;
        }
        if (src == 6) {
            *z80_reg8_ptr(dst) = z80_rd_fast(z80_hl());
            return 7;
        }
        if (dst == 6) {
            z80_wr_fast(z80_hl(), *z80_reg8_ptr(src));
            return 7;
        }
        *z80_reg8_ptr(dst) = *z80_reg8_ptr(src);
        return 4;
    }
    if (prefix == 0 && (op & 0xC0) == 0x80) {
        int kind = (op >> 3) & 7;
        int src = op & 7;
        uint8_t val = (src == 6) ? z80_rd_fast(z80_hl()) : *z80_reg8_ptr(src);

        if (kind == 0)
            z80.a = z80_add_fast(val);
        else if (kind == 4)
            z80.a = z80_and_fast(val);
        else if (kind == 6)
            z80.a = z80_or_fast(val);
        else
            z80.a = z80_alu(kind, val);
        return (src == 6) ? 7 : 4;
    }

    if (prefix == 0) {
        /* Compact fast paths for the common control-flow, stack, immediate-ALU
         * and register-pair opcodes that otherwise fall into the large generic
         * dispatcher. MK1/MK3 sound drivers spend most of their Z80 time here. */
        if ((op & 0xC7u) == 0xC4u) { /* CALL cc,nn */
            uint16_t nn = z80_fetch16_fast();

            if (z80_cond((op >> 3) & 7)) {
                uint16_t retpc = z80.pc;
                int fuse_ret = (budget > 17) && !z80.after_ei &&
                               !(z80.irq_pending && z80.iff1) &&
                               (z80_code_byte(nn) == 0xC9u);

                z80_push16(retpc);
                if (fuse_ret) {
                    (void)z80_pop16();
                    z80.pc = retpc;
                    return 27;
                }
                z80.pc = nn;
                return 17;
            }
            return 10;
        }
        if ((op & 0xC7u) == 0xC0u) { /* RET cc */
            if (z80_cond((op >> 3) & 7)) {
                z80.pc = z80_pop16();
                return 11;
            }
            return 5;
        }
        if (op == 0xC9u) { /* RET */
            z80.pc = z80_pop16();
            return 10;
        }
        if ((op & 0xC7u) == 0xC7u) { /* RST */
            z80_push16(z80.pc);
            z80.pc = (uint16_t)(((op >> 3) & 7) << 3);
            return 11;
        }
        if ((op & 0xCFu) == 0xC5u) { /* PUSH rr */
            int p = (op >> 4) & 3;

            {
                uint16_t v = (p == 3) ? (uint16_t)(((uint16_t)z80.a << 8) | z80.f) : z80_get_rp(0, p);

                z80_push16(v);
            }
            return 11;
        }
        if ((op & 0xCFu) == 0xC1u) { /* POP rr */
            int p = (op >> 4) & 3;
            uint16_t v = z80_pop16();

            if (p == 3) {
                z80.a = (uint8_t)(v >> 8);
                z80.f = (uint8_t)v;
            } else {
                z80_set_rp(0, p, v);
            }
            return 10;
        }
        if ((op & 0xC7u) == 0xC6u) { /* ALU A,n */
            z80.a = z80_alu((op >> 3) & 7, z80_fetch8_fast());
            return 7;
        }
        if ((op & 0xC7u) == 0xC2u) { /* JP cc,nn */
            uint16_t nn = z80_fetch16_fast();

            if (z80_cond((op >> 3) & 7))
                z80.pc = nn;
            return 10;
        }
        if ((op & 0xCFu) == 0x01u) { /* LD rr,nn */
            z80_set_rp(0, (op >> 4) & 3, z80_fetch16_fast());
            return 10;
        }
        if (((op & 0xC7u) == 0x04u) || ((op & 0xC7u) == 0x05u)) { /* INC/DEC r */
            int r = (op >> 3) & 7;

            if (r != 6) {
                uint8_t v = z80_get_reg8(0, r);

                v = ((op & 7u) == 4u) ? z80_inc8_val(v) : z80_dec8_val(v);
                z80_set_reg8(0, r, v);
                return 4;
            }
        }
        if ((op & 0xCFu) == 0x09u) { /* ADD HL,rr */
            z80_add_hl16(0, z80_get_rp(0, (op >> 4) & 3));
            return 11;
        }
        if ((op & 0xCFu) == 0x03u) { /* INC rr */
            int p = (op >> 4) & 3;

            z80_set_rp(0, p, (uint16_t)(z80_get_rp(0, p) + 1));
            return 6;
        }
        if ((op & 0xCFu) == 0x0Bu) { /* DEC rr */
            int p = (op >> 4) & 3;

            z80_set_rp(0, p, (uint16_t)(z80_get_rp(0, p) - 1));
            return 6;
        }
        if (op == 0x0Au) { /* LD A,(BC) */
            z80.a = z80_rd_fast(z80_bc());
            return 7;
        }
        if (op == 0xEBu) { /* EX DE,HL */
            uint8_t t = z80.d;

            z80.d = z80.h;
            z80.h = t;
            t = z80.e;
            z80.e = z80.l;
            z80.l = t;
            return 4;
        }
        if (op == 0xF9u) { /* LD SP,HL */
            z80.sp = z80_hl();
            return 6;
        }
    }

    if ((prefix == 0xDDu) || (prefix == 0xFDu)) {
        if ((op & 0xCFu) == 0xC5u) { /* PUSH IX/IY (or ignored-prefix rp) */
            int p = (op >> 4) & 3;
            uint16_t v = (p == 3) ? (uint16_t)(((uint16_t)z80.a << 8) | z80.f) : z80_get_rp(prefix, p);

            z80_push16(v);
            return 11;
        }
        if ((op & 0xCFu) == 0xC1u) { /* POP IX/IY */
            int p = (op >> 4) & 3;
            uint16_t v = z80_pop16();

            if (p == 3) {
                z80.a = (uint8_t)(v >> 8);
                z80.f = (uint8_t)v;
            } else {
                z80_set_rp(prefix, p, v);
            }
            return 10;
        }
        if ((op & 0xCFu) == 0x01u) { /* LD IX/IY,nn */
            z80_set_rp(prefix, (op >> 4) & 3, z80_fetch16_fast());
            return 10;
        }
        if ((op & 0xCFu) == 0x09u) { /* ADD IX/IY,rr */
            z80_add_hl16(prefix, z80_get_rp(prefix, (op >> 4) & 3));
            return 11;
        }
        if (((op & 0xC7u) == 0x04u) || ((op & 0xC7u) == 0x05u)) { /* INC/DEC r or (IX/IY+d) */
            int r = (op >> 3) & 7;

            if (r == 6) {
                uint16_t ea = z80_ea_indexed(prefix);
                uint8_t v = z80_rd_fast(ea);

                v = ((op & 7u) == 4u) ? z80_inc8_val(v) : z80_dec8_val(v);
                z80_wr_fast(ea, v);
                return 23;
            }
            {
                uint8_t v = z80_get_reg8(prefix, r);

                v = ((op & 7u) == 4u) ? z80_inc8_val(v) : z80_dec8_val(v);
                z80_set_reg8(prefix, r, v);
            }
            return 4;
        }
        if ((op & 0xCFu) == 0x03u) { /* INC IX/IY */
            int p = (op >> 4) & 3;

            z80_set_rp(prefix, p, (uint16_t)(z80_get_rp(prefix, p) + 1));
            return 6;
        }
        if ((op & 0xCFu) == 0x0Bu) { /* DEC IX/IY */
            int p = (op >> 4) & 3;

            z80_set_rp(prefix, p, (uint16_t)(z80_get_rp(prefix, p) - 1));
            return 6;
        }
        if (op == 0x36u) { /* LD (IX/IY+d),n */
            uint16_t ea = z80_ea_indexed(prefix);
            uint8_t n = z80_fetch8_fast();

            z80_wr_fast(ea, n);
            return 19;
        }
    }

    if (op == 0xCB)
        return z80_exec_cb(prefix, budget);

    if (prefix)
        return z80_exec_prefix(prefix, op);
    return z80_exec_generic(prefix, op);
}

static MD_ALWAYS_INLINE int z80_step(int budget)
{
    uint16_t pc = z80.pc;
    uint8_t op;
    int prefix = 0;

    if (pc < 0x4000) {
        op = g_md.zram[pc & 0x1FFF];
        z80.pc = (uint16_t)(pc + 1);
    } else {
        op = z80_fetch8();
    }

    while ((op == 0xDD) || (op == 0xFD)) {
        prefix = op;
        op = z80_fetch8();
    }
    if (op == 0xED)
        return z80_exec_ed();
    if ((prefix == 0) && (op == 0xCDu)) {
        uint16_t nn = z80_fetch16_fast();
        uint16_t retpc = z80.pc;

        if (budget > 17u) {
            uint8_t first = z80_code_byte(nn);

            if ((nn == 0x0041u) || (nn == 0x0387u)) {
                int sub;

                z80_push16(retpc);
                sub = (nn == 0x0041u) ? z80_fast_di_push_ret(nn, budget - 17)
                                      : z80_fast_push_check_ret(nn, budget - 17);
                if (sub > 0)
                    return 17 + sub;
                z80.pc = nn;
                return 17;
            }
            if (!z80.after_ei && !(z80.irq_pending && z80.iff1)) {
                if ((first == 0x3Au) &&
                    (z80_code_byte((uint16_t)(nn + 3u)) == 0xB7u) &&
                    (z80_code_byte((uint16_t)(nn + 4u)) == 0xC8u)) {
                    uint16_t addr = (uint16_t)(z80_code_byte((uint16_t)(nn + 1u)) |
                                               ((uint16_t)z80_code_byte((uint16_t)(nn + 2u)) << 8));
                    uint8_t v = z80_rd_fast(addr);

                    z80.a = v;
                    z80.f = (uint8_t)(z80_szx[v] | (z80_parity[v] ? ZF_P : 0));
                    if (v == 0u) {
                        uint16_t sp = (uint16_t)(z80.sp - 2u);

                        if (sp < 0x3FFEu) {
                            uint32_t off = sp & 0x1FFFu;

                            g_md.zram[off] = (uint8_t)retpc;
                            g_md.zram[off + 1u] = (uint8_t)(retpc >> 8);
                        } else {
                            z80_push16(retpc);
                            (void)z80_pop16();
                        }
                        z80.pc = retpc;
                        return 45;
                    }
                    z80_push16(retpc);
                    z80.pc = (uint16_t)(nn + 5u);
                    return 39;
                }
                if (first == 0xC9u) {
                    uint16_t sp = (uint16_t)(z80.sp - 2u);

                    if (sp < 0x3FFEu) {
                        uint32_t off = sp & 0x1FFFu;

                        g_md.zram[off] = (uint8_t)retpc;
                        g_md.zram[off + 1u] = (uint8_t)(retpc >> 8);
                    } else {
                        z80_push16(retpc);
                        (void)z80_pop16();
                    }
                    z80.pc = retpc;
                    return 27;
                }
            }
        }
        z80_push16(retpc);
        z80.pc = nn;
        return 17;
    }
    return z80_exec(prefix, op, budget);
}

static void z80_reset_cpu(void)
{
    memset(&z80, 0, sizeof(z80));
    z80.sp = 0xFFFF;
    z80.f = ZF_Z;
    z80_cycle_carry = 0;
}

/* Fast-forward common Z80 wait/delay loops while preserving their timing. */
static MD_NOINLINE int z80_fast_delay(int *leftp)
{
    int left = *leftp;
    uint16_t pc = z80.pc;
    int taken, k;

    if ((left <= 0) || z80.halted)
        return 0;
    if ((z80_code_byte(pc) != 0x10) || (z80_code_byte((uint16_t)(pc + 1)) != 0xFE))
        return 0;

    taken = (z80.b == 0) ? 255 : ((int)z80.b - 1);
    if ((taken > 0) && (left >= 13)) {
        k = (left * 20165) >> 18; /* exact left / 13 for left < 262144 */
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

static MD_NOINLINE int z80_fast_poll(int *leftp)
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

    b0 = z80_code_byte(pc);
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
        addr = (uint16_t)(z80_code_byte((uint16_t)(pc + 1)) | ((uint16_t)z80_code_byte((uint16_t)(pc + 2)) << 8));
    } else {
        return 0;
    }

    test = z80_code_byte((uint16_t)(pc + ldlen));
    if (test == 0xB7)
        is_and = 0;
    else if (test == 0xA7)
        is_and = 1;
    else
        return 0;

    br = z80_code_byte((uint16_t)(pc + ldlen + 1));
    if ((br & 0xC7) == 0xC2) {
        cc = (br >> 3) & 7;
        brlen = 3;
        cyc_taken = 10;
        cyc_not = 10;
        target = (uint16_t)(z80_code_byte((uint16_t)(pc + ldlen + 2)) |
                            ((uint16_t)z80_code_byte((uint16_t)(pc + ldlen + 3)) << 8));
        if (target != pc)
            return 0;
    } else if ((br & 0xE7) == 0x20) {
        int8_t d = (int8_t)z80_code_byte((uint16_t)(pc + ldlen + 2));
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

    v = z80_rd_fast(addr);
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
    k = 0;
    while (left >= cyc_iter) {
        left -= cyc_iter;
        k++;
    }
    if (k <= 0) {
        z80.a = (uint8_t)olda;
        z80.f = (uint8_t)oldf;
        return 0;
    }
    *leftp = left;
    return 1;
}

/* Recognize the common driver idle loop:
 *   loop: EXX; LD A,B; OR C; JR Z,broker; <work>; broker: EXX; LD A,(nn); OR A; JR Z,loop
 * When the shadow BC pair is zero and the mailbox byte is zero, each full
 * iteration only consumes 57 cycles and leaves A=0 / flags from OR 0. */
static MD_NOINLINE int z80_wait_loop_start(uint16_t pc, uint8_t op, uint16_t *addr_out, int *current_bc_out)
{
    uint16_t c, t;
    uint8_t b1;
    int check_current;

    if (pc >= 0x4000)
        return -1;
    if (op == 0xD9) {
        b1 = z80_code_byte((uint16_t)(pc + 1));
        if (b1 == 0x78) {
            c = pc;
        } else if (b1 == 0x3A) {
            t = pc;
            c = (uint16_t)(t + 7 + (int8_t)z80_code_byte((uint16_t)(t + 6)));
        } else {
            return -1;
        }
    } else if (op == 0x78) {
        if (z80_code_byte((uint16_t)(pc + 1)) != 0xB1)
            return -1;
        c = (uint16_t)(pc - 1);
    } else if (op == 0xB1) {
        c = (uint16_t)(pc - 2);
    } else if (op == 0x3A) {
        t = (uint16_t)(pc - 1);
        c = (uint16_t)(t + 7 + (int8_t)z80_code_byte((uint16_t)(t + 6)));
    } else if (op == 0xB7) {
        t = (uint16_t)(pc - 4);
        c = (uint16_t)(t + 7 + (int8_t)z80_code_byte((uint16_t)(t + 6)));
    } else if (op == 0x28) {
        if ((z80_code_byte((uint16_t)(pc - 3)) == 0xD9) && (z80_code_byte((uint16_t)(pc - 2)) == 0x78) &&
            (z80_code_byte((uint16_t)(pc - 1)) == 0xB1)) {
            c = (uint16_t)(pc - 3);
        } else {
            t = (uint16_t)(pc - 5);
            c = (uint16_t)(t + 7 + (int8_t)z80_code_byte((uint16_t)(t + 6)));
        }
    } else {
        return -1;
    }

    if ((c >= 0x4000) || (z80_code_byte(c) != 0xD9) || (z80_code_byte((uint16_t)(c + 1)) != 0x78) ||
        (z80_code_byte((uint16_t)(c + 2)) != 0xB1) || (z80_code_byte((uint16_t)(c + 3)) != 0x28))
        return -1;
    t = (uint16_t)(c + 5 + (int8_t)z80_code_byte((uint16_t)(c + 4)));
    if ((t >= 0x4000) || (z80_code_byte(t) != 0xD9) || (z80_code_byte((uint16_t)(t + 1)) != 0x3A) ||
        (z80_code_byte((uint16_t)(t + 4)) != 0xB7) || (z80_code_byte((uint16_t)(t + 5)) != 0x28))
        return -1;
    if ((uint16_t)(t + 7 + (int8_t)z80_code_byte((uint16_t)(t + 6))) != c)
        return -1;
    if ((pc != c) && (pc != (uint16_t)(c + 1)) && (pc != (uint16_t)(c + 2)) && (pc != (uint16_t)(c + 3)) &&
        (pc != t) && (pc != (uint16_t)(t + 1)) && (pc != (uint16_t)(t + 4)) && (pc != (uint16_t)(t + 5)))
        return -1;
    *addr_out = (uint16_t)(z80_code_byte((uint16_t)(t + 2)) | ((uint16_t)z80_code_byte((uint16_t)(t + 3)) << 8));
    if (*addr_out >= 0x4000)
        return -1;
    check_current = ((pc == (uint16_t)(c + 1)) || (pc == (uint16_t)(c + 2)) || (pc == (uint16_t)(c + 3)) ||
                     (pc == t));
    *current_bc_out = check_current;
    return (int)c;
}

static MD_NOINLINE int z80_fast_wait_loop(int *leftp, uint16_t addr, int check_current)
{
    int left = *leftp;
    int k;
    int bc_zero = check_current ? ((z80.b == 0) && (z80.c == 0)) : ((z80.b2 == 0) && (z80.c2 == 0));

    if ((left < 57) || !bc_zero || (g_md.zram[addr & 0x1FFF] != 0))
        return 0;
    k = left / 57;
    *leftp = left - k * 57;
    z80.a = 0;
    (void)z80_or_fast(0);
    return 1;
}

/* Fast-forward a common sound-driver tick wrapper:
 *   DI; PUSH AF; PUSH HL; LD HL,nn; LD A,(HL); OR A; JR Z,done
 *   done: POP HL; POP AF; EI; RET
 * When the byte at nn is zero, the whole wrapper only saves/restores
 * AF/HL and returns with interrupts enabled. */
static MD_NOINLINE int z80_fast_di_push_ret(uint16_t h, int budget)
{
    const uint8_t *code;
    uint16_t addr, target;
    int32_t disp;
    int left = budget;
    int total = 0;
    int full;

    if (h >= 0x3FC0u)
        return 0;
    code = &g_md.zram[h & 0x1FFF];
    if ((code[0] != 0xF3u) || (code[1] != 0xF5u) || (code[2] != 0xE5u) ||
        (code[3] != 0x21u) || (code[6] != 0x7Eu) || (code[7] != 0xB7u) ||
        (code[8] != 0x28u))
        return 0;
    addr = (uint16_t)(code[4] | ((uint16_t)code[5] << 8));
    if (addr >= 0x4000u)
        return 0;
    if (g_md.zram[addr & 0x1FFF] != 0)
        return 0;
    disp = (int8_t)code[9];
    target = (uint16_t)(h + 10u + (uint16_t)disp);
    if (target >= 0x3FC0u)
        return 0;
    if ((g_md.zram[(target + 0) & 0x1FFF] != 0xE1u) ||
        (g_md.zram[(target + 1) & 0x1FFF] != 0xF1u) ||
        (g_md.zram[(target + 2) & 0x1FFF] != 0xFBu) ||
        (g_md.zram[(target + 3) & 0x1FFF] != 0xC9u))
        return 0;
    {
        uint16_t sp = z80.sp;
        for (int i = 0; i < 4; i++) {
            uint16_t s = (uint16_t)(sp - 4u + (uint16_t)i);
            if ((s & 0x1FFF) == (addr & 0x1FFF))
                return 0;
        }
    }

    full = (budget > (93 - 64));
    /* DI (already fetched before z80_exec) */
    z80.iff1 = 0;
    z80.iff2 = 0;
    z80.pc = (uint16_t)(h + 1u);
    total += 4;
    left -= 4;
    if (!full && (left <= 0))
        return total;
    /* PUSH AF */
    z80_push16((uint16_t)(((uint16_t)z80.a << 8) | z80.f));
    z80.pc = (uint16_t)(h + 2u);
    total += 11;
    left -= 11;
    if (!full && (left <= 0))
        return total;
    /* PUSH HL */
    z80_push16(z80_hl());
    z80.pc = (uint16_t)(h + 3u);
    total += 11;
    left -= 11;
    if (!full && (left <= 0))
        return total;
    /* LD HL,nn */
    z80_set_hl(addr);
    z80.pc = (uint16_t)(h + 6u);
    total += 10;
    left -= 10;
    if (!full && (left <= 0))
        return total;
    /* LD A,(HL) */
    z80.a = z80_rd_fast(addr);
    z80.pc = (uint16_t)(h + 7u);
    total += 7;
    left -= 7;
    if (!full && (left <= 0))
        return total;
    /* OR A */
    z80.a = z80_or_fast(z80.a);
    z80.pc = (uint16_t)(h + 8u);
    total += 4;
    left -= 4;
    if (!full && (left <= 0))
        return total;
    /* JR Z,target (taken) */
    z80.pc = target;
    total += 12;
    left -= 12;
    if (!full && (left <= 0))
        return total;
    /* POP HL */
    {
        uint16_t v = z80_pop16();

        z80_set_hl(v);
    }
    z80.pc = (uint16_t)(target + 1u);
    total += 10;
    left -= 10;
    if (!full && (left <= 0))
        return total;
    /* POP AF */
    {
        uint16_t v = z80_pop16();

        z80.a = (uint8_t)(v >> 8);
        z80.f = (uint8_t)v;
    }
    z80.pc = (uint16_t)(target + 2u);
    total += 10;
    left -= 10;
    if (!full && (left <= 0))
        return total;
    /* EI */
    z80.iff1 = 1;
    z80.iff2 = 1;
    z80.after_ei = 1;
    z80.pc = (uint16_t)(target + 3u);
    total += 4;
    left -= 4;
    if (!full && (left <= 0))
        return total;
    if (z80_fast_irq_block)
        z80.after_ei = 0;
    /* RET */
    z80.pc = z80_pop16();
    total += 10;
    return total;
}

/* Fast-forward the idle path of a two-flag sound tick wrapper:
 *   PUSH AF; PUSH IX; LD A,(nn1); BIT 7,A; JR NZ,next1; <busy path>
 * next1: LD A,(nn2); BIT 7,A; JR NZ,done; <busy path>
 * done: POP IX; POP AF; RET */
static MD_NOINLINE int z80_fast_push_check_ret(uint16_t h, int budget)
{
    const uint8_t *code;
    uint16_t addr1, addr2, t1, t2;
    int left = budget;
    int total = 0;
    int full;

    if (h >= 0x3FC0u)
        return 0;
    code = &g_md.zram[h & 0x1FFF];
    if ((code[0] != 0xF5u) || (code[1] != 0xDDu) || (code[2] != 0xE5u) ||
        (code[3] != 0x3Au) || (code[6] != 0xCBu) || (code[7] != 0x7Fu) ||
        (code[8] != 0x20u))
        return 0;
    addr1 = (uint16_t)(code[4] | ((uint16_t)code[5] << 8));
    if (addr1 >= 0x4000u)
        return 0;
    t1 = (uint16_t)(h + 10u + (uint16_t)(int8_t)code[9]);
    if (t1 >= 0x3FC0u)
        return 0;
    if ((g_md.zram[(t1 + 0) & 0x1FFF] != 0x3Au) ||
        (g_md.zram[(t1 + 3) & 0x1FFF] != 0xCBu) ||
        (g_md.zram[(t1 + 4) & 0x1FFF] != 0x7Fu) ||
        (g_md.zram[(t1 + 5) & 0x1FFF] != 0x20u))
        return 0;
    addr2 = (uint16_t)(g_md.zram[(t1 + 1) & 0x1FFF] |
                       ((uint16_t)g_md.zram[(t1 + 2) & 0x1FFF] << 8));
    if (addr2 >= 0x4000u)
        return 0;
    t2 = (uint16_t)(t1 + 7u + (uint16_t)(int8_t)g_md.zram[(t1 + 6) & 0x1FFF]);
    if (t2 >= 0x3FC0u)
        return 0;
    if ((g_md.zram[(t2 + 0) & 0x1FFF] != 0xDDu) ||
        (g_md.zram[(t2 + 1) & 0x1FFF] != 0xE1u) ||
        (g_md.zram[(t2 + 2) & 0x1FFF] != 0xF1u) ||
        (g_md.zram[(t2 + 3) & 0x1FFF] != 0xC9u))
        return 0;
    if (((g_md.zram[addr1 & 0x1FFF] & 0x80u) == 0) ||
        ((g_md.zram[addr2 & 0x1FFF] & 0x80u) == 0))
        return 0;
    {
        uint16_t sp = z80.sp;
        for (int i = 0; i < 4; i++) {
            uint16_t s = (uint16_t)(sp - 4u + (uint16_t)i);
            if (((s & 0x1FFF) == (addr1 & 0x1FFF)) ||
                ((s & 0x1FFF) == (addr2 & 0x1FFF)))
                return 0;
        }
    }

    full = (budget > (118 - 64));
    /* PUSH AF (already fetched) */
    z80_push16((uint16_t)(((uint16_t)z80.a << 8) | z80.f));
    z80.pc = (uint16_t)(h + 1u);
    total += 11;
    left -= 11;
    if (!full && (left <= 0))
        return total;
    /* PUSH IX */
    z80_push16(z80.ix);
    z80.pc = (uint16_t)(h + 3u);
    total += 11;
    left -= 11;
    if (!full && (left <= 0))
        return total;
    /* LD A,(addr1) */
    z80.a = z80_rd_fast(addr1);
    z80.pc = (uint16_t)(h + 6u);
    total += 13;
    left -= 13;
    if (!full && (left <= 0))
        return total;
    /* BIT 7,A */
    {
        uint8_t v = z80.a;
        uint8_t f = (uint8_t)((z80.f & ZF_C) | ZF_H | (v & (ZF_Y | ZF_X)));

        if (v & 0x80u)
            f |= ZF_S;
        else
            f |= (uint8_t)(ZF_Z | ZF_P);
        z80.f = f;
    }
    z80.pc = (uint16_t)(h + 8u);
    total += 8;
    left -= 8;
    if (!full && (left <= 0))
        return total;
    /* JR NZ,t1 (taken) */
    z80.pc = t1;
    total += 12;
    left -= 12;
    if (!full && (left <= 0))
        return total;
    /* LD A,(addr2) */
    z80.a = z80_rd_fast(addr2);
    z80.pc = (uint16_t)(t1 + 3u);
    total += 13;
    left -= 13;
    if (!full && (left <= 0))
        return total;
    /* BIT 7,A */
    {
        uint8_t v = z80.a;
        uint8_t f = (uint8_t)((z80.f & ZF_C) | ZF_H | (v & (ZF_Y | ZF_X)));

        if (v & 0x80u)
            f |= ZF_S;
        else
            f |= (uint8_t)(ZF_Z | ZF_P);
        z80.f = f;
    }
    z80.pc = (uint16_t)(t1 + 5u);
    total += 8;
    left -= 8;
    if (!full && (left <= 0))
        return total;
    /* JR NZ,t2 (taken) */
    z80.pc = t2;
    total += 12;
    left -= 12;
    if (!full && (left <= 0))
        return total;
    /* POP IX */
    z80.ix = z80_pop16();
    z80.pc = (uint16_t)(t2 + 2u);
    total += 10;
    left -= 10;
    if (!full && (left <= 0))
        return total;
    /* POP AF */
    {
        uint16_t v = z80_pop16();

        z80.a = (uint8_t)(v >> 8);
        z80.f = (uint8_t)v;
    }
    z80.pc = (uint16_t)(t2 + 3u);
    total += 10;
    left -= 10;
    if (!full && (left <= 0))
        return total;
    /* RET */
    z80.pc = z80_pop16();
    total += 10;
    return total;
}

static MD_ALWAYS_INLINE int z80_take_interrupt(void)
{
    z80.irq_pending = 0;
    z80.halted = 0;
    z80.iff1 = 0;
    z80.iff2 = 0;
    if (z80.im == 2) {
        uint16_t vec = (uint16_t)(((uint16_t)z80.i << 8) | 0xFFu);
        uint16_t target = (uint16_t)(z80_rd(vec) | ((uint16_t)z80_rd((uint16_t)(vec + 1)) << 8));

        z80_push16(z80.pc);
        z80.pc = target;
        return 19;
    }
    z80_push16(z80.pc);
    z80.pc = 0x0038;
    return 13;
}

static MD_NOINLINE void z80_run_cycles(int cycles)
{
    int left = cycles + z80_cycle_carry;
    int irq_mode = z80.after_ei || (z80.irq_pending && z80.iff1);

    z80_cycle_carry = 0;
    z80_fast_irq_block = irq_mode;
    if (left <= 0)
        return;

    if (!z80.halted && !irq_mode) {
        uint16_t pc = z80.pc;
        uint8_t op0 = z80_code_byte(pc);

        if (op0 == 0x10) {
            if ((z80_code_byte((uint16_t)(pc + 1)) == 0xFE) && z80_fast_delay(&left)) {
                z80_cycle_carry = left;
                return;
            }
        } else if ((op0 == 0x7E) || (op0 == 0x1A) || (op0 == 0x3A)) {
            uint16_t tp = (uint16_t)(pc + ((op0 == 0x3A) ? 3 : 1));
            uint8_t t = z80_code_byte(tp);

            if (((t == 0xB7) || (t == 0xA7)) && z80_fast_poll(&left)) {
                z80_cycle_carry = left;
                return;
            }
        }
        if ((op0 == 0xD9) || (op0 == 0x78) || (op0 == 0xB1) || (op0 == 0x3A) || (op0 == 0xB7) ||
            ((op0 == 0x28) && (pc > 0))) {
            uint16_t wait_addr;
            int check_current;

            if (z80_wait_loop_start(pc, op0, &wait_addr, &check_current) >= 0)
                (void)z80_fast_wait_loop(&left, wait_addr, check_current);
        }
    }

    if (!irq_mode) {
        while ((left > 0) && !z80.halted)
            left -= z80_step(left);
    } else {
        while ((left > 0) && !z80.halted) {
            int grace = 0;

            if (z80.after_ei) {
                z80.after_ei = 0;
                grace = 1;
            } else if (z80.irq_pending && z80.iff1) {
                left -= z80_take_interrupt();
                if (left <= 0)
                    break;
            }
            if (grace)
                z80_after_ei_grace = 1;
            left -= z80_step(left);
            if (grace)
                z80_after_ei_grace = 0;
        }
    }
    if (!z80.halted && (left > -64))
        z80_cycle_carry = left;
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
    uint8_t am_enable; /* register 0x60 bit 7 */
    uint8_t am_shift;  /* channel AMS shift 0..8 */
    uint8_t eg_id;     /* 0..23 flat slot index */
    uint8_t eg_bucket; /* current rate shift 0..11, 12 when inactive */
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
    uint8_t pms; /* LFO PM depth 0..7 */
    uint8_t ams; /* LFO AM shift 0..8 */
    int32_t fb_hist[2];
    int32_t mem;
} YMChannel;

typedef struct
{
    YMChannel ch[6];
    uint8_t addr[2];
    uint8_t dac_enable;
    uint8_t dac_data;
    uint8_t status;
} YM2612;

static YM2612 ym;
static int16_t ym_sin_tab[1024];
static uint16_t ym_gain_tab[YM_ENV_QUIET];
static uint16_t ym_gain_tab_ssf2[YM_ENV_QUIET];
static const uint16_t *ym_gain_active;
static uint32_t ym_eg_cnt;
static int ym_eg_prescale;
static uint32_t ym_eg_masks[12];
static uint16_t ym_eg_bucket_mask;
static uint8_t ym_lfo_enabled, ym_lfo_rate, ym_lfo_overflow;
static uint16_t ym_lfo_timer;
static uint8_t ym_lfo_cnt, ym_lfo_am, ym_lfo_pm;
static uint8_t ym_pm_mask;
static uint32_t ym_am_mask;
/* YM2612 timers. The counter clock equals the 53267 Hz native FM sample
 * rate, while chip_sample() runs at CHIP_RATE (26633 Hz), so each chip
 * sample advances the timers by two native ticks. */
static uint16_t ym_ta;
static uint32_t ym_tal;
static int32_t ym_tac;
static uint8_t ym_tb;
static uint32_t ym_tbl;
static int32_t ym_tbc;
static uint8_t ym_timer_mode;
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

/* LFO tables (from Genesis Plus GX / MAME YM2612 core). */
static const uint8_t ym_lfo_samples_per_step[8] = {108, 77, 71, 67, 62, 44, 8, 5};
static const uint8_t ym_lfo_ams_depth_shift[4] = {8, 3, 1, 0};
static const uint8_t ym_lfo_pm_output[7 * 8][8] = {
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 1, 1, 2, 2, 2, 3}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 1}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 1, 1, 2, 2, 2, 3}, {0, 0, 2, 3, 4, 4, 5, 6}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 1, 1}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 0, 1, 1, 1, 1, 2}, {0, 0, 1, 1, 2, 2, 2, 3}, {0, 0, 2, 3, 4, 4, 5, 6}, {0, 0, 4, 6, 8, 8, 0xA, 0xC}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 0, 1, 1, 1, 2, 2}, {0, 0, 1, 1, 2, 2, 3, 3}, {0, 0, 1, 2, 2, 2, 3, 4}, {0, 0, 2, 3, 4, 4, 5, 6}, {0, 0, 4, 6, 8, 8, 0xA, 0xC}, {0, 0, 8, 0xC, 0x10, 0x10, 0x14, 0x18}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 2, 2, 2, 2}, {0, 0, 0, 2, 2, 2, 4, 4}, {0, 0, 2, 2, 4, 4, 6, 6}, {0, 0, 2, 4, 4, 4, 6, 8}, {0, 0, 4, 6, 8, 8, 0xA, 0xC}, {0, 0, 8, 0xC, 0x10, 0x10, 0x14, 0x18}, {0, 0, 0x10, 0x18, 0x20, 0x20, 0x28, 0x30}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 4, 4, 4, 4}, {0, 0, 0, 4, 4, 4, 8, 8}, {0, 0, 4, 4, 8, 8, 0xC, 0xC}, {0, 0, 4, 8, 8, 8, 0xC, 0x10}, {0, 0, 8, 0xC, 0x10, 0x10, 0x14, 0x18}, {0, 0, 0x10, 0x18, 0x20, 0x20, 0x28, 0x30}, {0, 0, 0x20, 0x30, 0x40, 0x40, 0x50, 0x60}};

static uint32_t ym_rate_pack(int idx)
{
    int sh = ym_eg_rate_shift[idx];
    int sel = ym_eg_rate_select[idx];
    return ym_eg_inc_pack[sel] | ((uint32_t)sh << 24);
}

static MD_ALWAYS_INLINE int ym_ctz24(uint32_t x)
{
    int n = 0;

    if (!(x & 0xFFFFu)) {
        n += 16;
        x >>= 16;
    }
    if (!(x & 0xFFu)) {
        n += 8;
        x >>= 8;
    }
    if (!(x & 0xFu)) {
        n += 4;
        x >>= 4;
    }
    if (!(x & 0x3u)) {
        n += 2;
        x >>= 2;
    }
    if (!(x & 0x1u))
        n++;
    return n;
}

static MD_ALWAYS_INLINE void ym_slot_sync_bucket(YMSlot *s)
{
    uint8_t b = s->state ? (uint8_t)(s->eg_pack[(s->state - 1) & 3] >> 24) : 12;

    if (b != s->eg_bucket) {
        uint32_t bit = 1u << s->eg_id;
        if (s->eg_bucket < 12) {
            ym_eg_masks[s->eg_bucket] &= ~bit;
            if (!ym_eg_masks[s->eg_bucket])
                ym_eg_bucket_mask &= (uint16_t) ~(1u << s->eg_bucket);
        }
        if (b < 12) {
            if (!ym_eg_masks[b])
                ym_eg_bucket_mask |= (uint16_t)(1u << b);
            ym_eg_masks[b] |= bit;
        }
        s->eg_bucket = b;
    }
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
    ym_slot_sync_bucket(s);
}

static uint32_t ym_phase_inc(const YMSlot *s, int fn, int blk, int kcode, int lfo_offset)
{
    int dt = (int)ym_dt_tab[s->dt & 3][kcode];
    int32_t inc;
    uint32_t mul;

    if (s->dt & 4)
        dt = -dt;

    inc = ((fn << 1) + lfo_offset) & 0xFFF;
    inc = (inc << blk) >> 2;
    inc += dt;
    inc &= (1 << 17) - 1;

    mul = (s->mul == 0) ? 1u : ((uint32_t)s->mul * 2u);
    inc = (int32_t)(((uint32_t)inc * mul) >> 1);
    /* Native-rate 20-bit phase counter -> 32-bit phase at CHIP_RATE. */
    return ((uint32_t)inc) << 13;
}

static int ym_lfo_pm_offset(const YMChannel *ch, int fn)
{
    int n = (fn >> 4) & 0x7F;
    int pm = ym_lfo_pm;
    int step = (pm & 7) ^ ((pm & 8) ? 7 : 0);
    int depth = ch->pms;
    int value = 0;
    int b;

    for (b = 0; b < 7; b++) {
        if (n & (1 << b))
            value += (int)ym_lfo_pm_output[b * 8 + depth][step];
    }
    return (pm & 16) ? -value : value;
}

static void ym_update_channel_incr(YMChannel *ch)
{
    int fn = ((int)(ch->fnum_hi & 7) << 8) | (int)ch->fnum_lo;
    int blk = (ch->fnum_hi >> 3) & 7;
    int kcode = (blk << 2) | (int)ym_opn_fktable[fn >> 7];
    int lfo_offset = (ym_lfo_enabled && ch->pms) ? ym_lfo_pm_offset(ch, fn) : 0;
    int s;

    for (s = 0; s < 4; s++)
        ch->slot[s].incr = ym_phase_inc(&ch->slot[s], fn, blk, kcode, lfo_offset);
}

static void ym_update_channel(YMChannel *ch)
{
    int fn = ((int)(ch->fnum_hi & 7) << 8) | (int)ch->fnum_lo;
    int blk = (ch->fnum_hi >> 3) & 7;
    int kcode = (blk << 2) | (int)ym_opn_fktable[fn >> 7];
    int lfo_offset = (ym_lfo_enabled && ch->pms) ? ym_lfo_pm_offset(ch, fn) : 0;
    int s;

    ch->kcode = (uint8_t)kcode;
    for (s = 0; s < 4; s++) {
        YMSlot *sl = &ch->slot[s];
        int ksr = kcode >> sl->ksr_bits;

        sl->incr = ym_phase_inc(sl, fn, blk, kcode, lfo_offset);
        sl->ksr = (uint8_t)ksr;
        ym_update_slot_rates(sl);
    }
}

static MD_ALWAYS_INLINE void ym_update_gain(YMSlot *s)
{
    unsigned vol = s->vol_out;

    if (s->am_enable)
        vol += (unsigned)ym_lfo_am >> s->am_shift;
    s->gain = (vol < YM_ENV_QUIET) ? ym_gain_active[vol] : 0;
}

static void ym_refresh_pm_channels(void)
{
    uint8_t mask = ym_pm_mask;
    int c = 0;

    while (mask) {
        if (mask & 1)
            ym_update_channel_incr(&ym.ch[c]);
        mask >>= 1;
        c++;
    }
}

static void ym_refresh_am_gains(void)
{
    uint32_t mask = ym_am_mask;

    while (mask) {
        int i = ym_ctz24(mask);
        mask &= mask - 1;
        ym_update_gain(&ym.ch[i >> 2].slot[i & 3]);
    }
}

static MD_NOINLINE void ym_lfo_advance(void)
{
    int n;

    for (n = 0; n < 2; n++) {
        ym_lfo_timer++;
        if (ym_lfo_timer >= ym_lfo_overflow) {
            ym_lfo_timer = 0;
            ym_lfo_cnt = (uint8_t)((ym_lfo_cnt + 1) & 127);
            if (ym_lfo_cnt < 64)
                ym_lfo_am = (uint8_t)((ym_lfo_cnt ^ 63) << 1);
            else
                ym_lfo_am = (uint8_t)((ym_lfo_cnt & 63) << 1);
            ym_lfo_pm = (uint8_t)(ym_lfo_cnt >> 2);
            ym_refresh_am_gains();
            if ((ym_lfo_cnt & 3) == 0)
                ym_refresh_pm_channels();
        }
    }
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
    ym_slot_sync_bucket(s);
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
    ym_slot_sync_bucket(s);
}

static void ym_eg_tick_slot(YMSlot *s, uint32_t eg_cnt, int sh)
{
    uint32_t pack;
    int inc_index, inc_val, volume;
    uint8_t old_state = s->state;

    pack = s->eg_pack[(s->state - 1) & 3];
    inc_index = (int)((pack >> (((eg_cnt >> sh) & 7) * 3)) & 7);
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
            if (volume >= (int)s->sl)
                s->state = 2;
            break;
        case 2: /* sustain */
            volume += inc_val;
            if (volume >= 1023) {
                volume = 1023;
                s->state = 0;
            }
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

    if ((volume != (int)s->volume) || (s->state != old_state)) {
        s->volume = (uint16_t)volume;
        s->vol_out = (uint16_t)(volume + s->tl);
        ym_update_gain(s);
        if (s->state != old_state)
            ym_slot_sync_bucket(s);
    }
}

static void ym_eg_tick_all(uint32_t eg_cnt)
{
    int tz = ym_ctz24(eg_cnt);
    uint32_t due = (tz >= 11) ? 0xFFFu : ((1u << (tz + 1)) - 1u);
    uint32_t buckets = (uint32_t)ym_eg_bucket_mask & due;

    while (buckets) {
        int sh = ym_ctz24(buckets);
        uint32_t mask;

        buckets &= buckets - 1;
        mask = ym_eg_masks[sh];
        while (mask) {
            int i = ym_ctz24(mask);
            YMSlot *s;

            mask &= mask - 1;
            s = &ym.ch[i >> 2].slot[i & 3];
            ym_eg_tick_slot(s, eg_cnt, sh);
        }
    }
}

static void ym_reset(void)
{
    int c, s;

    memset(&ym, 0, sizeof(ym));
    memset(ym_eg_masks, 0, sizeof(ym_eg_masks));
    ym_eg_bucket_mask = 0;
    ym_eg_cnt = 0;
    ym_eg_prescale = 0;
    ym.dac_data = 0x80;
    ym_pm_mask = 0;
    ym_am_mask = 0;
    ym_lfo_enabled = 0;
    ym_lfo_rate = 0;
    ym_lfo_overflow = 0;
    ym_lfo_timer = 0;
    ym_lfo_cnt = 0;
    ym_lfo_am = 126;
    ym_lfo_pm = 0;
    ym_status = 0;
    ym_timer_mode = 0x30;
    ym_ta = 0;
    ym_tal = 1024;
    ym_tac = 0;
    ym_tb = 0;
    ym_tbl = 256u << 4;
    ym_tbc = 0;

    for (c = 0; c < 6; c++) {
        YMChannel *ch = &ym.ch[c];
        ch->pan = 3;
        ch->pms = 0;
        ch->ams = 8;
        for (s = 0; s < 4; s++) {
            YMSlot *sl = &ch->slot[s];
            sl->state = 0;
            sl->volume = 1023;
            sl->vol_out = 1023;
            sl->rr_rate = 34;
            sl->ksr_bits = 3;
            sl->am_enable = 0;
            sl->am_shift = 8;
            sl->eg_id = (uint8_t)(c * 4 + s);
            sl->eg_bucket = 12;
        }
        ym_update_channel(ch);
    }
}

static MD_ALWAYS_INLINE int32_t ym_op(YMSlot *s, int32_t mod)
{
    uint32_t phase;
    uint32_t idx;

    if (!s->gain) {
        if (!s->key)
            return 0;
        s->phase += s->incr;
        return 0;
    }
    phase = s->phase;
    s->phase = phase + s->incr;

    idx = ((phase >> 22) + ((uint32_t)mod >> 1)) & 1023;
    return ((int32_t)ym_sin_tab[idx] * (int32_t)s->gain) >> 16;
}

static MD_ALWAYS_INLINE int32_t ym_channel_sample(YMChannel *ch)
{
    YMSlot *s1 = &ch->slot[SLOT1];
    YMSlot *s2 = &ch->slot[SLOT2];
    YMSlot *s3 = &ch->slot[SLOT3];
    YMSlot *s4 = &ch->slot[SLOT4];
    int algo = ch->algo & 7;
    int32_t prev_mem = ch->mem;
    int32_t m2 = ((algo <= 2) || (algo == 5)) ? prev_mem : 0;
    int32_t c2 = (algo == 3) ? prev_mem : 0;
    int32_t fb_mod = 0;
    int32_t o1, o2, o3, o4;
    int32_t out = 0;
    int32_t mem_out = 0;

    if (ch->fb) {
        int32_t sum = ch->fb_hist[0] + ch->fb_hist[1];
        /* Feedback modulation uses the full-phase op1 path (2x sensitivity). */
        fb_mod = (sum >> (10 - ch->fb)) << 1;
    }

    o1 = ym_op(s1, fb_mod);
    ch->fb_hist[1] = ch->fb_hist[0];
    ch->fb_hist[0] = o1;

    if (algo == 7)
        out = o1;
    if ((algo == 2) || (algo == 5))
        c2 = o1;

    o3 = ym_op(s3, m2);
    if (algo <= 4)
        c2 += o3;
    else
        out += o3;

    o2 = ym_op(s2, ((algo == 1) || (algo == 2) || (algo == 7)) ? 0 : o1);
    if (algo <= 3)
        mem_out = ((algo == 1) ? o1 : 0) + o2;
    else
        out += o2;

    o4 = ym_op(s4, c2);
    out += o4;

    if (algo <= 3)
        ch->mem = mem_out;
    else if (algo == 5)
        ch->mem = o1;

    return out;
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

        if ((ch->slot[0].gain | ch->slot[1].gain | ch->slot[2].gain | ch->slot[3].gain) == 0)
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

    /* Register 0x2B bit 7 selects the channel 6 DAC output instead of FM;
     * when clear the DAC is disconnected. */
    if (ym.dac_enable) {
        int32_t dac = ((int32_t)ym.dac_data - 128) << 6;

        if (ym.ch[5].pan & 2)
            l += (int)dac;
        if (ym.ch[5].pan & 1)
            r += (int)dac;
    }

    *out_l = l;
    *out_r = r;
}

static MD_NOINLINE void ym_write_reg(int c, int reg, uint8_t val)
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
                s->am_enable = (uint8_t)((val >> 7) & 1);
                if (s->am_enable)
                    ym_am_mask |= 1u << s->eg_id;
                else
                    ym_am_mask &= ~(1u << s->eg_id);
                ym_update_slot_rates(s);
                ym_update_gain(s);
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
        int s;

        ch->pan = (uint8_t)((val >> 6) & 3);
        ch->pms = (uint8_t)(val & 7);
        ch->ams = ym_lfo_ams_depth_shift[(val >> 4) & 3];
        for (s = 0; s < 4; s++) {
            ch->slot[s].am_shift = ch->ams;
            ym_update_gain(&ch->slot[s]);
        }
        if (ch->pms)
            ym_pm_mask |= (uint8_t)(1u << c);
        else
            ym_pm_mask &= (uint8_t) ~(1u << c);
        ym_update_channel_incr(ch);
        return;
    }
}

static MD_NOINLINE void ym_write_keyon(uint8_t val)
{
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
}

static MD_NOINLINE void ym_write_global(int reg, uint8_t val)
{
    if (reg == 0x22) {
        if (val & 8) {
            ym_lfo_rate = (uint8_t)(val & 7);
            ym_lfo_overflow = ym_lfo_samples_per_step[ym_lfo_rate];
            if (!ym_lfo_enabled) {
                ym_lfo_enabled = 1;
                ym_refresh_pm_channels();
            }
        } else {
            ym_lfo_enabled = 0;
            ym_lfo_rate = (uint8_t)(val & 7);
            ym_lfo_overflow = 0;
            ym_lfo_timer = 0;
            ym_lfo_cnt = 0;
            ym_lfo_pm = 0;
            ym_lfo_am = 126;
            ym_refresh_pm_channels();
            ym_refresh_am_gains();
        }
        return;
    }
    if (reg == 0x24) {
        ym_ta = (uint16_t)((ym_ta & 3u) | ((uint16_t)val << 2));
        ym_tal = 1024u - ym_ta;
        return;
    }
    if (reg == 0x25) {
        ym_ta = (uint16_t)((ym_ta & 0x3FCu) | (val & 3u));
        ym_tal = 1024u - ym_ta;
        return;
    }
    if (reg == 0x26) {
        ym_tb = val;
        ym_tbl = (uint32_t)(256u - val) << 4;
        return;
    }
    if (reg == 0x27) {
        if ((val & 1u) && !(ym_timer_mode & 1u))
            ym_tac = (int32_t)ym_tal;
        if ((val & 2u) && !(ym_timer_mode & 2u))
            ym_tbc = (int32_t)ym_tbl;
        ym_status &= (uint8_t)(~(val >> 4) & 3u);
        ym_timer_mode = val;
        return;
    }
    if (reg == 0x28) {
        ym_write_keyon(val);
        return;
    }
    if (reg == 0x2A) {
        ym.dac_data = val;
        return;
    }
    if (reg == 0x2B) {
        ym.dac_enable = (uint8_t)((val & 0x80) ? 1 : 0);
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
    if (a == 0x2A) {
        ym.dac_data = value;
        return;
    }
    if (a < 0x30) {
        ym_write_global(a, value);
        return;
    }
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
    return ym_status;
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

static MD_ALWAYS_INLINE void psg_run(int ticks)
{
    int i;

    for (i = 0; i < 3; i++) {
        int cnt = psg.tone_cnt[i] - ticks;
        while (cnt <= 0) {
            cnt += psg.tone_period[i];
            psg.tone_out[i] ^= 1;
            psg.lvl[i] = (int16_t)-psg.lvl[i];
        }
        psg.tone_cnt[i] = cnt;
    }

    {
        int nc = psg.noise_cnt - ticks;
        while (nc <= 0) {
            int out = psg.lfsr & 1;
            nc += psg.noise_period;
            if ((uint8_t)out != psg.noise_out) {
                int v = psg_vol[psg.vol[3] & 15];
                psg.noise_out = (uint8_t)out;
                psg.lvl[3] = (int16_t)(out ? v : -v);
            }
            psg.lfsr = (uint16_t)(psg.lfsr >> 1);
            if (out)
                psg.lfsr ^= (psg.noise_ctl & 4) ? 0x9000 : 0x8000;
        }
        psg.noise_cnt = nc;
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

    /* Generate a 1024-entry sine table using fixed-point rotation, with the
     * YM2612 half-step phase offset (sin((2i+1)*pi/1024)). */
    re = 1073736771LL;
    im = 3294193LL;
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
    ym_gain_tab_ssf2[0] = 16384;
    for (i = 1; i < YM_ENV_QUIET; i++) {
        ym_gain_tab[i] = (uint16_t)((ym_gain_tab[i - 1] * 64600) >> 16);
        ym_gain_tab_ssf2[i] = (uint16_t)((ym_gain_tab_ssf2[i - 1] * 64832) >> 16);
    }
    if (ym_gain_active == NULL)
        ym_gain_active = ym_gain_tab;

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

static MD_ALWAYS_INLINE void ym_advance_timers(void)
{
    if (ym_timer_mode & 1u) {
        ym_tac -= 2;
        if (ym_tac <= 0) {
            if (ym_timer_mode & 4u)
                ym_status |= 0x01;
            ym_tac += (int32_t)ym_tal;
            if (ym_tac <= 0)
                ym_tac = (int32_t)ym_tal;
        }
    }
    if (ym_timer_mode & 2u) {
        ym_tbc -= 2;
        if (ym_tbc <= 0) {
            if (ym_timer_mode & 8u)
                ym_status |= 0x02;
            do {
                ym_tbc += (int32_t)ym_tbl;
            } while (ym_tbc <= 0);
        }
    }
}

static void chip_sample(int16_t *out_l, int16_t *out_r)
{
    int yl, yr, pl;
    uint32_t cyc;

    z80_acc += Z80_CHIP_FRAC;
    cyc = Z80_CHIP_BASE;
    if (z80_acc >= CHIP_RATE) {
        z80_acc -= CHIP_RATE;
        cyc++;
    }
    if (z80_run_this_call || z80_early_mode)
        z80_run_cycles((int)cyc);

    ym_advance_timers();

    ym_eg_prescale += 2;
    if (ym_eg_prescale >= 3) {
        ym_eg_prescale -= 3;
        ym_eg_cnt++;
        if (ym_eg_cnt >= 4096)
            ym_eg_cnt = 1;
        ym_eg_tick_all(ym_eg_cnt);
    }

    ym_get_sample(&yl, &yr);
    if (ym_lfo_enabled)
        ym_lfo_advance();

    {
        uint32_t ticks = PSG_CHIP_BASE;

        psg_acc += PSG_CHIP_FRAC;
        if (psg_acc >= PSG_CHIP_RATE) {
            psg_acc -= PSG_CHIP_RATE;
            ticks++;
        }
        psg_run((int)ticks);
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
    /* SSF2's FM patches depend on the hardware 0.75 dB TL resolution. Keep the
     * legacy table for the already-validated titles so their output does not
     * change bit-for-bit. */
    ym_gain_active = g_md.mapper_ssf2 ? ym_gain_tab_ssf2 : ym_gain_tab;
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

void md_sound_z80_vblank(void)
{
    z80.irq_pending = 1;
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
    ym_gain_active = g_md.mapper_ssf2 ? ym_gain_tab_ssf2 : ym_gain_tab;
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
