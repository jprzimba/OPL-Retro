#include "md.h"

#if defined(__GNUC__)
#define M68K_FAST_INLINE static __attribute__((always_inline)) inline
#define M68K_NOINLINE    __attribute__((noinline))
#elif defined(_MSC_VER)
#define M68K_FAST_INLINE static __forceinline
#define M68K_NOINLINE    __declspec(noinline)
#else
#define M68K_FAST_INLINE static inline
#define M68K_NOINLINE
#endif


static inline int cpu_rom_open_bus(uint32_t addr)
{
    return g_md.rom_no_mirror && (addr >= g_md.rom_size);
}

static inline uint8_t cpu_read8(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr < 0x400000) {
        if (g_md.mapper_ssf2 || !g_md.rom_mask) {
            const uint8_t *p = g_md.rom_seg_ptr[(addr >> 16) & 0x3F];

            if (p != NULL)
                return p[addr & 0xFFFF];
        } else if (g_md.rom && g_md.rom_mask) {
            if (cpu_rom_open_bus(addr))
                return 0xFF;
            return g_md.rom[addr & g_md.rom_mask];
        }
    } else if (addr >= 0xE00000) {
        return g_md.ram[addr & 0xFFFF];
    }
    return md_read8(addr);
}

static inline uint16_t cpu_read16(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr < 0x400000) {
        if (g_md.mapper_ssf2 || !g_md.rom_mask) {
            const uint8_t *p = g_md.rom_seg_ptr[(addr >> 16) & 0x3F];
            uint32_t off = addr & 0xFFFF;

            if ((p != NULL) && (off <= 0xFFFEu))
                return (uint16_t)(((uint16_t)p[off] << 8) | p[off + 1]);
        } else if (g_md.rom && g_md.rom_mask) {
            uint32_t mask = g_md.rom_mask;
            uint32_t i;

            if (cpu_rom_open_bus(addr))
                return 0xFFFF;
            i = addr & mask;
            if (cpu_rom_open_bus(addr + 1))
                return (uint16_t)(((uint16_t)g_md.rom[i] << 8) | 0xFFu);
            return (uint16_t)(((uint16_t)g_md.rom[i] << 8) | g_md.rom[(i + 1) & mask]);
        }
    } else if (addr >= 0xE00000) {
        uint32_t i = addr & 0xFFFF;
        return (uint16_t)(((uint16_t)g_md.ram[i] << 8) | g_md.ram[(i + 1) & 0xFFFF]);
    }
    return md_read16(addr);
}

static inline uint32_t cpu_read32(uint32_t address)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr < 0x400000) {
        if (g_md.mapper_ssf2 || !g_md.rom_mask) {
            const uint8_t *p = g_md.rom_seg_ptr[(addr >> 16) & 0x3F];
            uint32_t off = addr & 0xFFFF;

            if ((p != NULL) && (off <= 0xFFFCu))
                return ((uint32_t)p[off] << 24) | ((uint32_t)p[off + 1] << 16) |
                       ((uint32_t)p[off + 2] << 8) | p[off + 3];
        } else if (g_md.rom && g_md.rom_mask) {
            uint32_t mask = g_md.rom_mask;
            uint32_t i, j;
            uint8_t b0, b1, b2, b3;

            if (cpu_rom_open_bus(addr))
                return 0xFFFFFFFFu;
            i = addr & mask;
            j = (i + 3) & mask;
            b0 = g_md.rom[i];
            b1 = cpu_rom_open_bus(addr + 1) ? 0xFF : g_md.rom[(i + 1) & mask];
            b2 = cpu_rom_open_bus(addr + 2) ? 0xFF : g_md.rom[(i + 2) & mask];
            b3 = cpu_rom_open_bus(addr + 3) ? 0xFF : g_md.rom[j];
            return ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) | ((uint32_t)b2 << 8) | b3;
        }
    } else if (addr >= 0xE00000) {
        uint32_t i = addr & 0xFFFF;
        return ((uint32_t)g_md.ram[i] << 24) | ((uint32_t)g_md.ram[(i + 1) & 0xFFFF] << 16) |
               ((uint32_t)g_md.ram[(i + 2) & 0xFFFF] << 8) | g_md.ram[(i + 3) & 0xFFFF];
    }
    return md_read32(addr);
}

static inline void cpu_write8(uint32_t address, uint8_t value)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr >= 0xE00000) {
        g_md.ram[addr & 0xFFFF] = value;
        return;
    }
    md_write8(addr, value);
}

static inline void cpu_write16(uint32_t address, uint16_t value)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr >= 0xE00000) {
        uint32_t i = addr & 0xFFFF;
        g_md.ram[i] = (uint8_t)(value >> 8);
        g_md.ram[(i + 1) & 0xFFFF] = (uint8_t)value;
        return;
    }
    if ((addr >= 0xC00000u) && (addr < 0xC00020u) && ((addr & 0x1Cu) == 0u)) {
        md_vdp_data_port(value);
        return;
    }
    md_write16(addr, value);
}

static inline void cpu_write32(uint32_t address, uint32_t value)
{
    uint32_t addr = address & 0xFFFFFF;

    if (addr >= 0xE00000) {
        uint32_t i = addr & 0xFFFF;
        g_md.ram[i] = (uint8_t)(value >> 24);
        g_md.ram[(i + 1) & 0xFFFF] = (uint8_t)(value >> 16);
        g_md.ram[(i + 2) & 0xFFFF] = (uint8_t)(value >> 8);
        g_md.ram[(i + 3) & 0xFFFF] = (uint8_t)value;
        return;
    }
    if ((addr >= 0xC00000u) && (addr < 0xC0001Eu) && ((addr & 0x1Cu) == 0u) &&
        (((addr + 2u) & 0x1Cu) == 0u)) {
        md_vdp_data_port((uint16_t)(value >> 16));
        md_vdp_data_port((uint16_t)value);
        return;
    }
    md_write32(addr, value);
}

#define md_read8   cpu_read8
#define md_read16  cpu_read16
#define md_read32  cpu_read32
#define md_write8  cpu_write8
#define md_write16 cpu_write16
#define md_write32 cpu_write32

enum {
    EA_DN = 0,
    EA_AN,
    EA_MEM,
    EA_IMM
};

typedef struct
{
    int kind;
    int reg;
    uint32_t addr;
    uint32_t imm;
} EA;

static inline uint32_t size_mask(int size)
{
    switch (size) {
        case 0:
            return 0x000000FFu;
        case 1:
            return 0x0000FFFFu;
        default:
            return 0xFFFFFFFFu;
    }
}

static inline uint32_t size_sign(int size)
{
    switch (size) {
        case 0:
            return 0x00000080u;
        case 1:
            return 0x00008000u;
        default:
            return 0x80000000u;
    }
}

static inline int size_step(int size)
{
    return 1 << size;
}

static inline int flag_get(M68K *cpu, int flag)
{
    return (cpu->sr & flag) != 0;
}

static inline void flag_set(M68K *cpu, int flag, int value)
{
    uint32_t f = (uint32_t)flag;
    cpu->sr = (cpu->sr & ~f) | (((uint32_t) - (int32_t)(value != 0)) & f);
}

static inline uint16_t fetch16(M68K *cpu)
{
    uint16_t value = md_read16(cpu->pc);
    cpu->pc += 2;
    cpu->cycles += 4;
    return value;
}

static inline uint32_t fetch32(M68K *cpu)
{
    uint32_t hi = fetch16(cpu);
    uint32_t lo = fetch16(cpu);
    return (hi << 16) | lo;
}

static void push16(M68K *cpu, uint16_t value)
{
    cpu->a[7] -= 2;
    md_write16(cpu->a[7], value);
}

static void push32(M68K *cpu, uint32_t value)
{
    cpu->a[7] -= 4;
    md_write32(cpu->a[7], value);
}

static uint16_t pop16(M68K *cpu)
{
    uint16_t value = md_read16(cpu->a[7]);
    cpu->a[7] += 2;
    return value;
}

static uint32_t pop32(M68K *cpu)
{
    uint32_t value = md_read32(cpu->a[7]);
    cpu->a[7] += 4;
    return value;
}

static EA ea_parse(M68K *cpu, int mode, int reg, int size)
{
    EA ea;
    ea.kind = EA_MEM;
    ea.reg = reg;
    ea.addr = 0;
    ea.imm = 0;

    switch (mode) {
        case 0:
            ea.kind = EA_DN;
            break;
        case 1:
            ea.kind = EA_AN;
            ea.addr = cpu->a[reg];
            break;
        case 2:
            ea.addr = cpu->a[reg];
            break;
        case 3: {
            int step = size_step(size);
            if ((size == 0) && (reg == 7))
                step = 2;
            ea.addr = cpu->a[reg];
            cpu->a[reg] += step;
            break;
        }
        case 4: {
            int step = size_step(size);
            if ((size == 0) && (reg == 7))
                step = 2;
            cpu->a[reg] -= step;
            ea.addr = cpu->a[reg];
            break;
        }
        case 5: {
            int16_t disp = (int16_t)fetch16(cpu);
            ea.addr = cpu->a[reg] + (int32_t)disp;
            break;
        }
        case 6: {
            uint16_t ext = fetch16(cpu);
            int32_t idx;
            int32_t disp = (int8_t)(ext & 0xFF);

            if (ext & 0x8000)
                idx = (int32_t)cpu->a[(ext >> 12) & 7];
            else
                idx = (int32_t)cpu->d[(ext >> 12) & 7];

            if ((ext & 0x0800) == 0)
                idx = (int16_t)idx;

            ea.addr = cpu->a[reg] + idx + disp;
            break;
        }
        case 7:
            switch (reg) {
                case 0:
                    ea.addr = (uint32_t)(int32_t)(int16_t)fetch16(cpu);
                    break;
                case 1:
                    ea.addr = fetch32(cpu);
                    break;
                case 2: {
                    uint32_t base = cpu->pc;
                    int16_t disp = (int16_t)fetch16(cpu);
                    ea.addr = base + (int32_t)disp;
                    break;
                }
                case 3: {
                    uint32_t base = cpu->pc;
                    uint16_t ext = fetch16(cpu);
                    int32_t idx;
                    int32_t disp = (int8_t)(ext & 0xFF);

                    if (ext & 0x8000)
                        idx = (int32_t)cpu->a[(ext >> 12) & 7];
                    else
                        idx = (int32_t)cpu->d[(ext >> 12) & 7];

                    if ((ext & 0x0800) == 0)
                        idx = (int16_t)idx;

                    ea.addr = base + idx + disp;
                    break;
                }
                case 4:
                    ea.kind = EA_IMM;
                    if (size == 0)
                        ea.imm = fetch16(cpu) & 0xFF;
                    else if (size == 1)
                        ea.imm = fetch16(cpu);
                    else
                        ea.imm = fetch32(cpu);
                    break;
                default:
                    break;
            }
            break;
        default:
            break;
    }

    return ea;
}

static uint32_t ea_read(M68K *cpu, const EA *ea, int size)
{
    uint32_t mask = size_mask(size);
    uint32_t value = 0;

    switch (ea->kind) {
        case EA_DN:
            value = cpu->d[ea->reg];
            break;
        case EA_AN:
            value = cpu->a[ea->reg];
            break;
        case EA_IMM:
            value = ea->imm;
            break;
        default:
            cpu->cycles += 4;
            if (size == 0)
                value = md_read8(ea->addr);
            else if (size == 1)
                value = md_read16(ea->addr);
            else
                value = md_read32(ea->addr);
            break;
    }

    return value & mask;
}

static void set_dreg(M68K *cpu, int reg, int size, uint32_t value)
{
    switch (size) {
        case 0:
            cpu->d[reg] = (cpu->d[reg] & 0xFFFFFF00u) | (value & 0xFFu);
            break;
        case 1:
            cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | (value & 0xFFFFu);
            break;
        default:
            cpu->d[reg] = value;
            break;
    }
}

static void ea_write(M68K *cpu, const EA *ea, int size, uint32_t value)
{
    switch (ea->kind) {
        case EA_DN:
            set_dreg(cpu, ea->reg, size, value);
            break;
        case EA_AN:
            cpu->a[ea->reg] = value;
            break;
        default:
            cpu->cycles += 4;
            if (size == 0)
                md_write8(ea->addr, (uint8_t)value);
            else if (size == 1)
                md_write16(ea->addr, (uint16_t)value);
            else
                md_write32(ea->addr, value);
            break;
    }
}

static uint32_t ea_control_address(const EA *ea)
{
    if (ea->kind == EA_MEM)
        return ea->addr;
    if (ea->kind == EA_AN)
        return ea->addr;
    return ea->imm;
}

static void set_nz(M68K *cpu, uint32_t value, int size)
{
    uint32_t sign = size_sign(size);
    uint32_t flags = (((uint32_t) - (int32_t)((value & sign) != 0)) & FLAG_N) |
                     (((uint32_t) - (int32_t)((value & size_mask(size)) == 0)) & FLAG_Z);
    cpu->sr = (cpu->sr & ~(FLAG_N | FLAG_Z)) | flags;
}

static void set_logic_flags(M68K *cpu, uint32_t value, int size)
{
    set_nz(cpu, value, size);
    flag_set(cpu, FLAG_V, 0);
    flag_set(cpu, FLAG_C, 0);
}

static uint32_t add_flags(M68K *cpu, uint32_t a, uint32_t b, uint32_t carry, int size, int keep_z)
{
    uint32_t mask = size_mask(size);
    uint32_t sign = size_sign(size);
    uint32_t res, sum;
    int cf, vf;
    int old_z = (cpu->sr & FLAG_Z) != 0;

    a &= mask;
    b &= mask;
    if (size == 2) {
        uint32_t t = a + b;
        cf = (t < a) ? 1 : 0;
        sum = t + carry;
        if (sum < t)
            cf = 1;
        res = sum;
    } else {
        sum = a + b + carry;
        cf = (sum > mask) ? 1 : 0;
        res = sum & mask;
    }
    vf = ((~(a ^ b) & (a ^ res) & sign) != 0);

    set_nz(cpu, res, size);
    if (keep_z && (res == 0))
        flag_set(cpu, FLAG_Z, old_z);
    flag_set(cpu, FLAG_V, vf);
    flag_set(cpu, FLAG_C, cf);
    flag_set(cpu, FLAG_X, cf);
    return res;
}

static uint32_t sub_flags(M68K *cpu, uint32_t a, uint32_t b, uint32_t carry, int size, int keep_z)
{
    uint32_t mask = size_mask(size);
    uint32_t sign = size_sign(size);
    uint32_t res;
    int cf, vf;
    int old_z = (cpu->sr & FLAG_Z) != 0;

    a &= mask;
    b &= mask;
    if (size == 2) {
        cf = (a < b) || ((carry != 0) && (a == b));
        res = a - b - carry;
    } else {
        uint32_t sub = b + carry;
        cf = (a < sub) ? 1 : 0;
        res = (a - sub) & mask;
    }
    vf = (((a ^ b) & (a ^ res) & sign) != 0);

    set_nz(cpu, res, size);
    if (keep_z && (res == 0))
        flag_set(cpu, FLAG_Z, old_z);
    flag_set(cpu, FLAG_V, vf);
    flag_set(cpu, FLAG_C, cf);
    flag_set(cpu, FLAG_X, cf);
    return res;
}

static void cmp_flags(M68K *cpu, uint32_t a, uint32_t b, int size)
{
    int saved_x = flag_get(cpu, FLAG_X);
    sub_flags(cpu, a, b, 0, size, 0);
    flag_set(cpu, FLAG_X, saved_x);
}

static inline int cond_true(M68K *cpu, int cc)
{
    switch (cc & 0xF) {
        case 0:
            return 1;
        case 1:
            return 0;
        case 2:
            return !flag_get(cpu, FLAG_C) && !flag_get(cpu, FLAG_Z);
        case 3:
            return flag_get(cpu, FLAG_C) || flag_get(cpu, FLAG_Z);
        case 4:
            return !flag_get(cpu, FLAG_C);
        case 5:
            return flag_get(cpu, FLAG_C);
        case 6:
            return !flag_get(cpu, FLAG_Z);
        case 7:
            return flag_get(cpu, FLAG_Z);
        case 8:
            return !flag_get(cpu, FLAG_V);
        case 9:
            return flag_get(cpu, FLAG_V);
        case 10:
            return !flag_get(cpu, FLAG_N);
        case 11:
            return flag_get(cpu, FLAG_N);
        case 12:
            return flag_get(cpu, FLAG_N) == flag_get(cpu, FLAG_V);
        case 13:
            return flag_get(cpu, FLAG_N) != flag_get(cpu, FLAG_V);
        case 14:
            return !flag_get(cpu, FLAG_Z) && (flag_get(cpu, FLAG_N) == flag_get(cpu, FLAG_V));
        default:
            return flag_get(cpu, FLAG_Z) || (flag_get(cpu, FLAG_N) != flag_get(cpu, FLAG_V));
    }
}

M68K_FAST_INLINE int m68k_cond_fast(M68K *cpu, int cc)
{
    uint32_t sr = cpu->sr;

    switch (cc & 0xF) {
        case 0:
            return 1;
        case 1:
            return 0;
        case 2:
            return (sr & (FLAG_C | FLAG_Z)) == 0;
        case 3:
            return (sr & (FLAG_C | FLAG_Z)) != 0;
        case 4:
            return (sr & FLAG_C) == 0;
        case 5:
            return (sr & FLAG_C) != 0;
        case 6:
            return (sr & FLAG_Z) == 0;
        case 7:
            return (sr & FLAG_Z) != 0;
        case 8:
            return (sr & FLAG_V) == 0;
        case 9:
            return (sr & FLAG_V) != 0;
        case 10:
            return (sr & FLAG_N) == 0;
        case 11:
            return (sr & FLAG_N) != 0;
        case 12:
            return ((sr & FLAG_N) != 0) == ((sr & FLAG_V) != 0);
        case 13:
            return ((sr & FLAG_N) != 0) != ((sr & FLAG_V) != 0);
        case 14:
            return ((sr & FLAG_Z) == 0) && (((sr & FLAG_N) != 0) == ((sr & FLAG_V) != 0));
        default:
            return ((sr & FLAG_Z) != 0) || (((sr & FLAG_N) != 0) != ((sr & FLAG_V) != 0));
    }
}

static inline void m68k_swap_stacks(M68K *cpu)
{
    uint32_t sp = cpu->a[7];

    cpu->a[7] = cpu->usp;
    cpu->usp = sp;
}

static inline void m68k_set_sr(M68K *cpu, uint32_t new_sr)
{
    new_sr &= 0xA71Fu;
    if (((cpu->sr ^ new_sr) & SR_S) != 0)
        m68k_swap_stacks(cpu);
    cpu->sr = new_sr;
}

static inline void m68k_rte(M68K *cpu)
{
    uint16_t new_sr = pop16(cpu);
    uint32_t new_pc = pop32(cpu);

    if (((cpu->sr ^ new_sr) & SR_S) != 0)
        m68k_swap_stacks(cpu);
    cpu->sr = (uint32_t)new_sr & 0xA71Fu;
    cpu->pc = new_pc;
}

static void m68k_exception(M68K *cpu, int vector)
{
    uint32_t handler = md_read32((uint32_t)vector * 4);
    uint32_t old_sr = cpu->sr;

    if ((vector == 4) || (vector == 10) || (vector == 11) || (handler == 0) || (handler == 0xFFFFFFFFu)) {
        cpu->fault = 1;
        cpu->fault_vector = vector;
        cpu->fault_pc = (cpu->pc >= 2) ? (cpu->pc - 2) : cpu->pc;
        cpu->fault_opcode = md_read16(cpu->fault_pc);
        cpu->halted = 1;
        return;
    }

    if ((cpu->sr & SR_S) == 0)
        m68k_swap_stacks(cpu);
    cpu->sr |= SR_S;
    cpu->sr &= ~SR_T;
    push32(cpu, cpu->pc);
    push16(cpu, (uint16_t)old_sr);
    cpu->pc = handler;
}

static uint32_t do_shift(M68K *cpu, int type, int dir, int count, int size, uint32_t value)
{
    uint32_t mask = size_mask(size);
    uint32_t sign = size_sign(size);
    int bits = 8 << size;
    int cf = 0;
    int vf = 0;
    int xf = flag_get(cpu, FLAG_X);
    uint32_t res = value & mask;

    if (type == 3)
        count %= bits;
    else if (type == 2)
        count %= (bits + 1);

    if (count == 0) {
        set_nz(cpu, res, size);
        flag_set(cpu, FLAG_V, 0);
        flag_set(cpu, FLAG_C, 0);
        return res;
    }

    for (int i = 0; i < count; i++) {
        if (dir) {
            if (type == 0) {
                int old_sign = (res & sign) != 0;
                cf = old_sign;
                xf = cf;
                res = (res << 1) & mask;
                if (((res & sign) != 0) != old_sign)
                    vf = 1;
            } else if (type == 1) {
                cf = (res & sign) != 0;
                xf = cf;
                res = (res << 1) & mask;
            } else if (type == 2) {
                int old_sign = (res & sign) != 0;
                cf = old_sign;
                res = ((res << 1) & mask) | (xf ? 1 : 0);
                xf = cf;
            } else {
                int old_sign = (res & sign) != 0;
                cf = old_sign;
                res = ((res << 1) & mask) | (cf ? 1 : 0);
            }
        } else {
            if (type == 0) {
                int old_sign = (res & sign) != 0;
                cf = res & 1;
                xf = cf;
                res >>= 1;
                if (old_sign)
                    res |= sign;
            } else if (type == 1) {
                cf = res & 1;
                xf = cf;
                res >>= 1;
            } else if (type == 2) {
                int in = xf;
                cf = res & 1;
                res >>= 1;
                if (in)
                    res |= sign;
                xf = cf;
            } else {
                cf = res & 1;
                res >>= 1;
                if (cf)
                    res |= sign;
            }
        }
    }

    res &= mask;
    set_nz(cpu, res, size);
    flag_set(cpu, FLAG_V, (type == 0) ? vf : 0);
    flag_set(cpu, FLAG_C, cf);
    if (type == 0 || type == 1 || type == 2)
        flag_set(cpu, FLAG_X, xf);
    return res;
}

static uint32_t bcd_add(M68K *cpu, uint32_t dst, uint32_t src, int keep_z)
{
    int x = flag_get(cpu, FLAG_X) ? 1 : 0;
    int lo = (int)(dst & 0xF) + (int)(src & 0xF) + x;
    int hi = (int)((dst >> 4) & 0xF) + (int)((src >> 4) & 0xF);
    int carry = 0;
    int z = flag_get(cpu, FLAG_Z);
    uint8_t res;

    if (lo > 9) {
        lo += 6;
        hi++;
    }
    if (hi > 9) {
        hi += 6;
        carry = 1;
    }
    res = (uint8_t)(((hi & 0xF) << 4) | (lo & 0xF));
    flag_set(cpu, FLAG_C, carry);
    flag_set(cpu, FLAG_X, carry);
    if (keep_z && (res != 0))
        z = 0;
    else
        z = (res == 0);
    flag_set(cpu, FLAG_Z, z);
    flag_set(cpu, FLAG_N, (res & 0x80) != 0);
    flag_set(cpu, FLAG_V, ((~(dst ^ src) & (dst ^ res) & 0x80) != 0));
    return res;
}

static uint32_t bcd_sub(M68K *cpu, uint32_t dst, uint32_t src, int keep_z)
{
    int x = flag_get(cpu, FLAG_X) ? 1 : 0;
    int lo = (int)(dst & 0xF) - (int)(src & 0xF) - x;
    int hi = (int)((dst >> 4) & 0xF) - (int)((src >> 4) & 0xF);
    int borrow = 0;
    int z = flag_get(cpu, FLAG_Z);
    uint8_t res;

    if (lo < 0) {
        lo -= 6;
        hi--;
    }
    if (hi < 0) {
        hi -= 6;
        borrow = 1;
    }
    res = (uint8_t)(((hi & 0xF) << 4) | (lo & 0xF));
    flag_set(cpu, FLAG_C, borrow);
    flag_set(cpu, FLAG_X, borrow);
    if (keep_z && (res != 0))
        z = 0;
    else
        z = (res == 0);
    flag_set(cpu, FLAG_Z, z);
    flag_set(cpu, FLAG_N, (res & 0x80) != 0);
    flag_set(cpu, FLAG_V, (((dst ^ src) & (dst ^ res) & 0x80) != 0));
    return res;
}

static void do_movem(M68K *cpu, uint16_t op)
{
    int d = (op >> 10) & 1;
    int long_size = (op >> 6) & 1;
    int size = long_size ? 2 : 1;
    int step = size_step(size);
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    uint16_t mask = fetch16(cpu);
    int count = 0;

    for (int i = 0; i < 16; i++) {
        if (mask & (1u << i))
            count++;
    }
    if (count == 0)
        return;

    if (!d) {
        uint32_t addr;
        if (mode == 4) {
            addr = cpu->a[reg];
            for (int bit = 0; bit < 16; bit++) {
                if (!(mask & (1u << bit)))
                    continue;
                uint32_t val;
                if (bit < 8)
                    val = cpu->a[7 - bit];
                else
                    val = cpu->d[15 - bit];
                addr -= step;
                if (size == 0)
                    md_write8(addr, (uint8_t)val);
                else if (size == 1)
                    md_write16(addr, (uint16_t)val);
                else
                    md_write32(addr, val);
            }
            cpu->a[reg] = addr;
        } else if (mode == 3) {
            addr = cpu->a[reg];
            for (int bit = 0; bit < 16; bit++) {
                if (!(mask & (1u << bit)))
                    continue;
                uint32_t val = (bit < 8) ? cpu->d[bit] : cpu->a[bit - 8];
                if (size == 0)
                    md_write8(addr, (uint8_t)val);
                else if (size == 1)
                    md_write16(addr, (uint16_t)val);
                else
                    md_write32(addr, val);
                addr += step;
            }
            cpu->a[reg] = addr;
        } else {
            EA ea = ea_parse(cpu, mode, reg, size);
            addr = ea.addr;
            for (int bit = 0; bit < 16; bit++) {
                if (!(mask & (1u << bit)))
                    continue;
                uint32_t val = (bit < 8) ? cpu->d[bit] : cpu->a[bit - 8];
                if (size == 0)
                    md_write8(addr, (uint8_t)val);
                else if (size == 1)
                    md_write16(addr, (uint16_t)val);
                else
                    md_write32(addr, val);
                addr += step;
            }
        }
    } else {
        uint32_t addr;
        if (mode == 3) {
            addr = cpu->a[reg];
        } else {
            EA ea = ea_parse(cpu, mode, reg, size);
            addr = ea.addr;
        }
        for (int bit = 0; bit < 16; bit++) {
            if (!(mask & (1u << bit)))
                continue;
            uint32_t val;
            if (size == 0)
                val = md_read8(addr);
            else if (size == 1)
                val = (uint32_t)(int32_t)(int16_t)md_read16(addr);
            else
                val = md_read32(addr);
            if (bit < 8)
                set_dreg(cpu, bit, size, val);
            else
                cpu->a[bit - 8] = val;
            addr += step;
        }
        if (mode == 3)
            cpu->a[reg] = addr;
    }
}

static void do_bit_op(M68K *cpu, uint16_t op, int dynamic)
{
    int ea_mode = (op >> 3) & 7;
    int ea_reg = op & 7;
    int op_type = (op >> 6) & 3;
    uint32_t bit = dynamic ? cpu->d[(op >> 9) & 7] : fetch16(cpu);
    int is_dn = (ea_mode == 0);
    EA ea;
    uint32_t val;
    uint32_t bit_mask;
    int old_bit;

    if (is_dn) {
        bit &= 31;
        bit_mask = 1u << bit;
    } else {
        bit &= 7;
        bit_mask = 1u << bit;
    }

    ea = ea_parse(cpu, ea_mode, ea_reg, is_dn ? 2 : 0);
    val = ea_read(cpu, &ea, is_dn ? 2 : 0);
    old_bit = (val & bit_mask) != 0;
    flag_set(cpu, FLAG_Z, !old_bit);

    if (op_type == 1)
        val ^= bit_mask;
    else if (op_type == 2)
        val &= ~bit_mask;
    else if (op_type == 3)
        val |= bit_mask;

    if (op_type != 0)
        ea_write(cpu, &ea, is_dn ? 2 : 0, val);
}

static void do_movep(M68K *cpu, uint16_t op)
{
    int dn = (op >> 9) & 7;
    int an = op & 7;
    int oo = (op >> 6) & 3;
    int32_t disp = (int16_t)fetch16(cpu);
    uint32_t addr = cpu->a[an] + disp;

    if (oo < 2) {
        if (oo == 0) {
            uint32_t v = ((uint32_t)md_read8(addr) << 8) | md_read8(addr + 2);
            cpu->d[dn] = (cpu->d[dn] & 0xFFFF0000u) | v;
        } else {
            uint32_t v = ((uint32_t)md_read8(addr) << 24) | ((uint32_t)md_read8(addr + 2) << 16) |
                         ((uint32_t)md_read8(addr + 4) << 8) | md_read8(addr + 6);
            cpu->d[dn] = v;
        }
    } else {
        if (oo == 2) {
            md_write8(addr, (uint8_t)(cpu->d[dn] >> 8));
            md_write8(addr + 2, (uint8_t)cpu->d[dn]);
        } else {
            md_write8(addr, (uint8_t)(cpu->d[dn] >> 24));
            md_write8(addr + 2, (uint8_t)(cpu->d[dn] >> 16));
            md_write8(addr + 4, (uint8_t)(cpu->d[dn] >> 8));
            md_write8(addr + 6, (uint8_t)cpu->d[dn]);
        }
    }
}

static void do_lea(M68K *cpu, uint16_t op)
{
    int an = (op >> 9) & 7;
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    EA ea;

    if (mode == 1) {
        cpu->a[an] = cpu->a[reg];
        return;
    }
    ea = ea_parse(cpu, mode, reg, 2);
    cpu->a[an] = ea_control_address(&ea);
}

static void do_mulu(M68K *cpu, uint16_t op, int signed_mul)
{
    int dn = (op >> 9) & 7;
    EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
    uint32_t src = ea_read(cpu, &ea, 1);
    uint32_t res;

    if (signed_mul)
        res = (uint32_t)((int32_t)(int16_t)cpu->d[dn] * (int32_t)(int16_t)src);
    else
        res = (uint32_t)((uint32_t)(uint16_t)cpu->d[dn] * (uint32_t)(uint16_t)src);

    cpu->d[dn] = res;
    set_nz(cpu, res, 2);
    flag_set(cpu, FLAG_V, 0);
    flag_set(cpu, FLAG_C, 0);
}

static void do_div(M68K *cpu, uint16_t op, int signed_div)
{
    int dn = (op >> 9) & 7;
    EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
    uint32_t src = ea_read(cpu, &ea, 1);
    uint32_t dividend = cpu->d[dn];

    if (src == 0) {
        m68k_exception(cpu, 5);
        return;
    }

    if (!signed_div) {
        uint32_t quotient = dividend / src;
        uint32_t remainder = dividend % src;
        if (quotient > 0xFFFFu) {
            flag_set(cpu, FLAG_V, 1);
            flag_set(cpu, FLAG_C, 0);
            return;
        }
        cpu->d[dn] = (remainder << 16) | (quotient & 0xFFFFu);
        set_nz(cpu, quotient, 1);
        flag_set(cpu, FLAG_V, 0);
        flag_set(cpu, FLAG_C, 0);
    } else {
        int64_t a = (int64_t)(int32_t)dividend;
        int32_t b = (int32_t)(int16_t)src;
        int64_t q = a / b;
        int64_t r = a % b;
        if ((q > 32767) || (q < -32768)) {
            flag_set(cpu, FLAG_V, 1);
            flag_set(cpu, FLAG_C, 0);
            return;
        }
        cpu->d[dn] = ((uint32_t)(uint16_t)(int16_t)r << 16) | ((uint32_t)q & 0xFFFFu);
        set_nz(cpu, (uint32_t)q, 1);
        flag_set(cpu, FLAG_V, 0);
        flag_set(cpu, FLAG_C, 0);
    }
}

static void do_addx(M68K *cpu, uint16_t op, int subtract, int size)
{
    int reg1 = (op >> 9) & 7;
    int reg2 = op & 7;
    int mode = (op >> 3) & 7;

    if (mode == 0) {
        uint32_t dst = cpu->d[reg1] & size_mask(size);
        uint32_t src = cpu->d[reg2] & size_mask(size);
        uint32_t res = subtract ? sub_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1) : add_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1);
        set_dreg(cpu, reg1, size, res);
    } else {
        int step = size_step(size);
        uint32_t sa, da, src, dst, res;

        cpu->a[reg2] -= step;
        cpu->a[reg1] -= step;
        sa = cpu->a[reg2];
        da = cpu->a[reg1];
        if (size == 0) {
            src = md_read8(sa);
            dst = md_read8(da);
        } else if (size == 1) {
            src = md_read16(sa);
            dst = md_read16(da);
        } else {
            src = md_read32(sa);
            dst = md_read32(da);
        }
        res = subtract ? sub_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1) : add_flags(cpu, dst, src, flag_get(cpu, FLAG_X), size, 1);
        if (size == 0)
            md_write8(da, (uint8_t)res);
        else if (size == 1)
            md_write16(da, (uint16_t)res);
        else
            md_write32(da, res);
    }
}

static void do_bcd_mem(M68K *cpu, uint16_t op, int add)
{
    int reg1 = (op >> 9) & 7;
    int reg2 = op & 7;
    uint32_t a, b;

    if ((op & 0x38) == 0) {
        a = cpu->d[reg1] & 0xFF;
        b = cpu->d[reg2] & 0xFF;
        set_dreg(cpu, reg1, 0, add ? bcd_add(cpu, a, b, 1) : bcd_sub(cpu, a, b, 1));
    } else {
        cpu->a[reg2] -= 1;
        cpu->a[reg1] -= 1;
        a = md_read8(cpu->a[reg1]);
        b = md_read8(cpu->a[reg2]);
        md_write8(cpu->a[reg1], (uint8_t)(add ? bcd_add(cpu, a, b, 1) : bcd_sub(cpu, a, b, 1)));
    }
}

static void do_scc(M68K *cpu, uint16_t op)
{
    int cc = (op >> 8) & 0xF;
    EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 0);
    ea_write(cpu, &ea, 0, cond_true(cpu, cc) ? 0xFF : 0x00);
}

static inline void do_dbcc(M68K *cpu, uint16_t op)
{
    int cc = (op >> 8) & 0xF;
    int reg = op & 7;
    uint32_t base = cpu->pc;
    int16_t disp = (int16_t)fetch16(cpu);

    if (!cond_true(cpu, cc)) {
        uint16_t val = (uint16_t)((cpu->d[reg] & 0xFFFFu) - 1);
        cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | val;
        if (val != 0xFFFFu)
            cpu->pc = base + disp;
    }
}

static void exec_op(M68K *cpu, uint16_t op, uint32_t op_pc)
{
    int line = (op >> 12) & 0xF;

    switch (line) {
        case 0x0: {
            int group = (op >> 9) & 7;
            int size = (op >> 6) & 3;

            if (op & 0x0100) {
                if ((op & 0x0038) == 0x0008)
                    do_movep(cpu, op);
                else
                    do_bit_op(cpu, op, 1);
            } else if ((op & 0xFE00) == 0x0800) {
                do_bit_op(cpu, op, 0);
            } else if ((group == 0) || (group == 1) || (group == 2) || (group == 3) || (group == 5) || (group == 6)) {
                if (((op & 0x003F) == 0x003C) && ((group == 0) || (group == 1) || (group == 5))) {
                    uint32_t imm = fetch16(cpu);
                    if (size == 0) {
                        imm &= 0xFFu;
                        if (group == 0)
                            cpu->sr = (cpu->sr & ~0x001Fu) | ((cpu->sr | imm) & 0x001Fu);
                        else if (group == 1)
                            cpu->sr = (cpu->sr & ~0x001Fu) | (cpu->sr & imm & 0x001Fu);
                        else
                            cpu->sr = (cpu->sr & ~0x001Fu) | ((cpu->sr ^ imm) & 0x001Fu);
                    } else {
                        uint32_t new_sr;

                        if (group == 0)
                            new_sr = cpu->sr | imm;
                        else if (group == 1)
                            new_sr = cpu->sr & imm;
                        else
                            new_sr = cpu->sr ^ imm;
                        m68k_set_sr(cpu, new_sr);
                    }
                } else {
                    uint32_t imm;
                    EA ea;
                    uint32_t dst;
                    int dst_size = size;

                    if (dst_size == 3)
                        dst_size = 2;

                    if (dst_size == 0)
                        imm = fetch16(cpu) & 0xFF;
                    else if (dst_size == 1)
                        imm = fetch16(cpu);
                    else
                        imm = fetch32(cpu);

                    if (((op >> 3) & 7) == 0) {
                        int dn = op & 7;
                        uint32_t res;

                        dst = cpu->d[dn] & size_mask(dst_size);
                        if (group == 0) {
                            res = dst | imm;
                            set_dreg(cpu, dn, dst_size, res);
                            set_logic_flags(cpu, res, dst_size);
                        } else if (group == 1) {
                            res = dst & imm;
                            set_dreg(cpu, dn, dst_size, res);
                            set_logic_flags(cpu, res, dst_size);
                        } else if (group == 2) {
                            res = sub_flags(cpu, dst, imm, 0, dst_size, 0);
                            set_dreg(cpu, dn, dst_size, res);
                        } else if (group == 3) {
                            res = add_flags(cpu, dst, imm, 0, dst_size, 0);
                            set_dreg(cpu, dn, dst_size, res);
                        } else if (group == 5) {
                            res = dst ^ imm;
                            set_dreg(cpu, dn, dst_size, res);
                            set_logic_flags(cpu, res, dst_size);
                        } else {
                            cmp_flags(cpu, dst, imm, dst_size);
                        }
                    } else {
                        ea = ea_parse(cpu, (op >> 3) & 7, op & 7, dst_size);
                        dst = ea_read(cpu, &ea, dst_size);

                        switch (group) {
                            case 0: {
                                uint32_t res = dst | imm;
                                ea_write(cpu, &ea, dst_size, res);
                                set_logic_flags(cpu, res, dst_size);
                                break;
                            }
                            case 1: {
                                uint32_t res = dst & imm;
                                ea_write(cpu, &ea, dst_size, res);
                                set_logic_flags(cpu, res, dst_size);
                                break;
                            }
                            case 2: {
                                uint32_t res = sub_flags(cpu, dst, imm, 0, dst_size, 0);
                                ea_write(cpu, &ea, dst_size, res);
                                break;
                            }
                            case 3: {
                                uint32_t res = add_flags(cpu, dst, imm, 0, dst_size, 0);
                                ea_write(cpu, &ea, dst_size, res);
                                break;
                            }
                            case 5: {
                                uint32_t res = dst ^ imm;
                                ea_write(cpu, &ea, dst_size, res);
                                set_logic_flags(cpu, res, dst_size);
                                break;
                            }
                            case 6:
                                cmp_flags(cpu, dst, imm, dst_size);
                                break;
                            default:
                                break;
                        }
                    }
                }
            } else {
                m68k_exception(cpu, 4);
            }
            break;
        }

        case 0x1:
        case 0x2:
        case 0x3: {
            int size;
            int src_mode = (op >> 3) & 7;
            int src_reg = op & 7;
            int dst_mode = (op >> 6) & 7;
            int dst_reg = (op >> 9) & 7;
            EA src, dst;
            uint32_t val;

            if (line == 1)
                size = 0;
            else if (line == 2)
                size = 2;
            else
                size = 1;

            src = ea_parse(cpu, src_mode, src_reg, size);
            val = ea_read(cpu, &src, size);

            if (dst_mode == 1) {
                if (size == 0) {
                    m68k_exception(cpu, 4);
                    break;
                }
                if (size == 1)
                    cpu->a[dst_reg] = (uint32_t)(int32_t)(int16_t)val;
                else
                    cpu->a[dst_reg] = val;
            } else {
                dst = ea_parse(cpu, dst_mode, dst_reg, size);
                ea_write(cpu, &dst, size, val);
                set_logic_flags(cpu, val, size);
            }
            break;
        }

        case 0x4: {
            if ((op & 0xFF00) == 0x4A00) {
                int size = (op >> 6) & 3;
                int mode = (op >> 3) & 7;
                int reg = op & 7;
                if (size < 3) {
                    uint32_t val;

                    if ((mode == 7) && (reg == 1)) {
                        uint32_t addr = fetch32(cpu);
                        cpu->cycles += 4;
                        if (size == 0)
                            val = md_read8(addr);
                        else if (size == 1)
                            val = md_read16(addr);
                        else
                            val = md_read32(addr);
                    } else {
                        EA ea = ea_parse(cpu, mode, reg, size);
                        val = ea_read(cpu, &ea, size);
                    }
                    set_nz(cpu, val, size);
                    flag_set(cpu, FLAG_V, 0);
                    flag_set(cpu, FLAG_C, 0);
                } else {
                    m68k_exception(cpu, 4);
                }
                break;
            }
            if (op == 0x4E75) {
                cpu->pc = pop32(cpu);
                break;
            }
            if (op == 0x4E71) {
                break;
            }
            if (op == 0x4E73) {
                m68k_rte(cpu);
                break;
            }
            if (op == 0x4EB9) {
                uint32_t target = fetch32(cpu);
                push32(cpu, cpu->pc);
                cpu->pc = target;
                break;
            }
            if (op == 0x4EBA) {
                uint32_t base = cpu->pc;
                int16_t disp = (int16_t)fetch16(cpu);
                push32(cpu, cpu->pc);
                cpu->pc = base + (int32_t)disp;
                break;
            }
            if ((op & 0xFF00) == 0x4E00) {
                if ((op & 0xFFC0) == 0x4E80) {
                    EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 2);
                    uint32_t target = ea_control_address(&ea);
                    push32(cpu, cpu->pc);
                    cpu->pc = target;
                } else if ((op & 0xFFC0) == 0x4EC0) {
                    EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 2);
                    cpu->pc = ea_control_address(&ea);
                } else if ((op & 0xFFF0) == 0x4E40) {
                    m68k_exception(cpu, 32 + (op & 0xF));
                } else if ((op & 0xFFF8) == 0x4E50) {
                    int an = op & 7;
                    int16_t disp = (int16_t)fetch16(cpu);
                    push32(cpu, cpu->a[an]);
                    cpu->a[an] = cpu->a[7];
                    cpu->a[7] += disp;
                } else if ((op & 0xFFF8) == 0x4E58) {
                    int an = op & 7;
                    cpu->a[7] = cpu->a[an];
                    cpu->a[an] = pop32(cpu);
                } else if ((op & 0xFFF8) == 0x4E60) {
                    cpu->usp = cpu->a[op & 7];
                } else if ((op & 0xFFF8) == 0x4E68) {
                    cpu->a[op & 7] = cpu->usp;
                } else {
                    switch (op) {
                        case 0x4E70:
                            break;
                        case 0x4E71:
                            break;
                        case 0x4E72: {
                            m68k_set_sr(cpu, fetch16(cpu));
                            cpu->stopped = 1;
                            break;
                        }
                        case 0x4E73: {
                            m68k_rte(cpu);
                            break;
                        }
                        case 0x4E75:
                            cpu->pc = pop32(cpu);
                            break;
                        case 0x4E76:
                            if (flag_get(cpu, FLAG_V))
                                m68k_exception(cpu, 7);
                            break;
                        case 0x4E77:
                            cpu->sr = (cpu->sr & 0xFF00u) | (pop16(cpu) & 0x00FFu);
                            cpu->pc = pop32(cpu);
                            break;
                        default:
                            m68k_exception(cpu, 4);
                            break;
                    }
                }
            } else if ((op & 0xF1C0) == 0x41C0) {
                do_lea(cpu, op);
            } else if ((op & 0xF1C0) == 0x4180) {
                int dn = (op >> 9) & 7;
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
                int16_t bound = (int16_t)ea_read(cpu, &ea, 1);
                int16_t regv = (int16_t)cpu->d[dn];
                if (regv < 0) {
                    flag_set(cpu, FLAG_N, 1);
                    m68k_exception(cpu, 6);
                } else if (regv > bound) {
                    flag_set(cpu, FLAG_N, 0);
                    m68k_exception(cpu, 6);
                }
            } else if ((op & 0xF900) == 0x4000) {
                int opk = (op >> 9) & 3;
                int size = (op >> 6) & 3;

                if (size == 3) {
                    if (opk == 0) {
                        EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
                        ea_write(cpu, &ea, 1, cpu->sr);
                    } else if (opk == 1) {
                        EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
                        ea_write(cpu, &ea, 1, cpu->sr & 0x001Fu);
                    } else if (opk == 2) {
                        EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
                        uint16_t v = (uint16_t)ea_read(cpu, &ea, 1);
                        cpu->sr = (cpu->sr & 0xFF00u) | (v & 0x001Fu);
                    } else {
                        EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 1);
                        m68k_set_sr(cpu, (uint16_t)ea_read(cpu, &ea, 1));
                    }
                } else {
                    EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
                    uint32_t val = ea_read(cpu, &ea, size);
                    uint32_t res;

                    if (opk == 0) {
                        res = sub_flags(cpu, 0, val, flag_get(cpu, FLAG_X), size, 1);
                        ea_write(cpu, &ea, size, res);
                    } else if (opk == 1) {
                        ea_write(cpu, &ea, size, 0);
                        flag_set(cpu, FLAG_N, 0);
                        flag_set(cpu, FLAG_Z, 1);
                        flag_set(cpu, FLAG_V, 0);
                        flag_set(cpu, FLAG_C, 0);
                    } else if (opk == 2) {
                        res = sub_flags(cpu, 0, val, 0, size, 0);
                        ea_write(cpu, &ea, size, res);
                    } else {
                        res = (~val) & size_mask(size);
                        ea_write(cpu, &ea, size, res);
                        set_logic_flags(cpu, res, size);
                    }
                }
            } else if ((op & 0xFFC0) == 0x4800) {
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 0);
                uint32_t val = ea_read(cpu, &ea, 0);
                uint32_t res = bcd_sub(cpu, 0, val, 1);
                ea_write(cpu, &ea, 0, res);
            } else if ((op & 0xFFC0) == 0x4840) {
                int mode = (op >> 3) & 7;
                int reg = op & 7;
                if (mode == 0) {
                    uint32_t v = cpu->d[reg];
                    cpu->d[reg] = (v >> 16) | (v << 16);
                    set_logic_flags(cpu, cpu->d[reg], 2);
                } else {
                    EA ea = ea_parse(cpu, mode, reg, 2);
                    uint32_t addr = ea_control_address(&ea);
                    push32(cpu, addr);
                }
            } else if ((op & 0xFFF8) == 0x4880) {
                int reg = op & 7;
                uint32_t v = (uint32_t)(int32_t)(int8_t)cpu->d[reg];
                set_dreg(cpu, reg, 1, v);
                set_logic_flags(cpu, v, 1);
            } else if ((op & 0xFFF8) == 0x48C0) {
                int reg = op & 7;
                uint32_t v = (uint32_t)(int32_t)(int16_t)cpu->d[reg];
                set_dreg(cpu, reg, 2, v);
                set_logic_flags(cpu, v, 2);
            } else if ((op & 0xFB80) == 0x4880) {
                do_movem(cpu, op);
            } else if (op == 0x4AFC) {
                m68k_exception(cpu, 4);
            } else if ((op & 0xFFC0) == 0x4AC0) {
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, 0);
                uint32_t val = ea_read(cpu, &ea, 0);
                val |= 0x80;
                ea_write(cpu, &ea, 0, val);
                set_logic_flags(cpu, val, 0);
            } else {
                m68k_exception(cpu, 4);
            }
            break;
        }

        case 0x5: {
            int size = (op >> 6) & 3;
            if (size == 3) {
                int mode = (op >> 3) & 7;
                if (mode == 1) {
                    do_dbcc(cpu, op);
                } else {
                    do_scc(cpu, op);
                }
            } else {
                int data = (op >> 9) & 7;
                int sub = (op >> 8) & 1;
                int mode = (op >> 3) & 7;
                int reg = op & 7;
                EA ea;

                if (data == 0)
                    data = 8;

                if (mode == 1) {
                    if (sub)
                        cpu->a[reg] -= data;
                    else
                        cpu->a[reg] += data;
                } else {
                    uint32_t val, res;
                    ea = ea_parse(cpu, mode, reg, size);
                    val = ea_read(cpu, &ea, size);
                    res = sub ? sub_flags(cpu, val, (uint32_t)data, 0, size, 0) : add_flags(cpu, val, (uint32_t)data, 0, size, 0);
                    ea_write(cpu, &ea, size, res);
                }
            }
            break;
        }

        case 0x6: {
            int cc = (op >> 8) & 0xF;
            uint8_t disp8 = (uint8_t)(op & 0xFF);
            uint32_t base = cpu->pc;
            int32_t disp;
            uint32_t ret_pc;

            if ((cc != 1) && (disp8 != 0)) {
                if ((cc == 0) || cond_true(cpu, cc))
                    cpu->pc += (int32_t)(int8_t)disp8;
                break;
            }

            if (cc == 1) {
                if (disp8 == 0) {
                    disp = (int16_t)fetch16(cpu);
                    ret_pc = cpu->pc;
                } else {
                    disp = (int8_t)disp8;
                    ret_pc = base;
                }
                push32(cpu, ret_pc);
                cpu->pc = base + (uint32_t)disp;
            } else {
                if (disp8 == 0) {
                    disp = (int16_t)fetch16(cpu);
                } else {
                    disp = (int8_t)disp8;
                }
                if ((cc == 0) || cond_true(cpu, cc))
                    cpu->pc = base + (uint32_t)disp;
            }
            break;
        }

        case 0x7: {
            if (op & 0x0100) {
                m68k_exception(cpu, 4);
            } else {
                int reg = (op >> 9) & 7;
                uint32_t val = (uint32_t)(int32_t)(int8_t)(op & 0xFF);
                cpu->d[reg] = val;
                set_logic_flags(cpu, val, 2);
            }
            break;
        }

        case 0x8:
        case 0xC: {
            int reg = (op >> 9) & 7;
            int opmode = (op >> 6) & 7;
            int is_and = (line == 0xC);

            if (is_and) {
                if ((op & 0xF1F8) == 0xC140) {
                    int rx = (op >> 9) & 7;
                    int ry = op & 7;
                    uint32_t t = cpu->d[rx];
                    cpu->d[rx] = cpu->d[ry];
                    cpu->d[ry] = t;
                    break;
                }
                if ((op & 0xF1F8) == 0xC148) {
                    int rx = (op >> 9) & 7;
                    int ry = op & 7;
                    uint32_t t = cpu->a[rx];
                    cpu->a[rx] = cpu->a[ry];
                    cpu->a[ry] = t;
                    break;
                }
                if ((op & 0xF1F8) == 0xC188) {
                    int rx = (op >> 9) & 7;
                    int ry = op & 7;
                    uint32_t t = cpu->d[rx];
                    cpu->d[rx] = cpu->a[ry];
                    cpu->a[ry] = t;
                    break;
                }
            }

            if (opmode == 3) {
                if (is_and)
                    do_mulu(cpu, op, 0);
                else
                    do_div(cpu, op, 0);
            } else if (opmode == 7) {
                if (is_and)
                    do_mulu(cpu, op, 1);
                else
                    do_div(cpu, op, 1);
            } else if ((opmode == 4) && (((op >> 3) & 7) <= 1)) {
                do_bcd_mem(cpu, op, is_and ? 1 : 0);
            } else if (opmode < 4) {
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, opmode);
                uint32_t src = ea_read(cpu, &ea, opmode);
                uint32_t dst = cpu->d[reg] & size_mask(opmode);
                uint32_t res = is_and ? (dst & src) : (dst | src);
                set_dreg(cpu, reg, opmode, res);
                set_logic_flags(cpu, res, opmode);
            } else {
                int size = opmode - 4;
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
                uint32_t src = cpu->d[reg] & size_mask(size);
                uint32_t dst = ea_read(cpu, &ea, size);
                uint32_t res = is_and ? (dst & src) : (dst | src);
                ea_write(cpu, &ea, size, res);
                set_logic_flags(cpu, res, size);
            }
            break;
        }

        case 0x9:
        case 0xD: {
            int reg = (op >> 9) & 7;
            int opmode = (op >> 6) & 7;
            int is_sub = (line == 0x9);

            if ((opmode == 3) || (opmode == 7)) {
                int size = (opmode == 3) ? 1 : 2;
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
                uint32_t src = ea_read(cpu, &ea, size);
                if (size == 1)
                    src = (uint32_t)(int32_t)(int16_t)src;
                if (is_sub)
                    cpu->a[reg] -= src;
                else
                    cpu->a[reg] += src;
            } else if (opmode < 4) {
                int size = opmode;
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
                uint32_t src = ea_read(cpu, &ea, size);
                uint32_t dst = cpu->d[reg] & size_mask(size);
                uint32_t res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
                set_dreg(cpu, reg, size, res);
            } else {
                int size = opmode - 4;
                int mode = (op >> 3) & 7;
                if ((mode == 0) || (mode == 1)) {
                    do_addx(cpu, op, is_sub, size);
                } else {
                    EA ea = ea_parse(cpu, mode, op & 7, size);
                    uint32_t src = cpu->d[reg] & size_mask(size);
                    uint32_t dst = ea_read(cpu, &ea, size);
                    uint32_t res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
                    ea_write(cpu, &ea, size, res);
                }
            }
            break;
        }

        case 0xB: {
            int reg = (op >> 9) & 7;
            int opmode = (op >> 6) & 7;

            if ((opmode == 3) || (opmode == 7)) {
                int size = (opmode == 3) ? 1 : 2;
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
                uint32_t src = ea_read(cpu, &ea, size);
                if (size == 1)
                    src = (uint32_t)(int32_t)(int16_t)src;
                cmp_flags(cpu, cpu->a[reg], src, 2);
            } else if (opmode < 4) {
                int size = opmode;
                EA ea = ea_parse(cpu, (op >> 3) & 7, op & 7, size);
                uint32_t src = ea_read(cpu, &ea, size);
                uint32_t dst = cpu->d[reg] & size_mask(size);
                cmp_flags(cpu, dst, src, size);
            } else {
                int size = opmode - 4;
                int mode = (op >> 3) & 7;
                if (mode == 1) {
                    int ay = reg;
                    int ax = op & 7;
                    uint32_t src, dst;
                    cpu->a[ay] += size_step(size);
                    cpu->a[ax] += size_step(size);
                    if (size == 0) {
                        src = md_read8(cpu->a[ay] - 1);
                        dst = md_read8(cpu->a[ax] - 1);
                    } else if (size == 1) {
                        src = md_read16(cpu->a[ay] - 2);
                        dst = md_read16(cpu->a[ax] - 2);
                    } else {
                        src = md_read32(cpu->a[ay] - 4);
                        dst = md_read32(cpu->a[ax] - 4);
                    }
                    cmp_flags(cpu, dst, src, size);
                } else {
                    EA ea = ea_parse(cpu, mode, op & 7, size);
                    uint32_t src = cpu->d[reg] & size_mask(size);
                    uint32_t dst = ea_read(cpu, &ea, size);
                    uint32_t res = dst ^ src;
                    ea_write(cpu, &ea, size, res);
                    set_logic_flags(cpu, res, size);
                }
            }
            break;
        }

        case 0xE: {
            if ((op & 0x00C0) == 0x00C0) {
                if (op & 0x0800) {
                    m68k_exception(cpu, 4);
                } else {
                    int type = (op >> 9) & 3;
                    int dir = (op >> 8) & 1;
                    int mode = (op >> 3) & 7;
                    int reg = op & 7;

                    if ((type == 3) && (mode == 7) && (reg == 1)) {
                        uint32_t addr = fetch32(cpu);
                        uint16_t val, res;
                        int cf;

                        cpu->cycles += 4;
                        val = md_read16(addr);
                        if (dir) {
                            cf = (val >> 15) & 1;
                            res = (uint16_t)((val << 1) | cf);
                        } else {
                            cf = val & 1;
                            res = (uint16_t)((val >> 1) | (cf << 15));
                        }
                        cpu->cycles += 4;
                        md_write16(addr, res);
                        set_nz(cpu, res, 1);
                        flag_set(cpu, FLAG_V, 0);
                        flag_set(cpu, FLAG_C, cf);
                    } else {
                        EA ea = ea_parse(cpu, mode, reg, 1);
                        uint32_t val = ea_read(cpu, &ea, 1);
                        uint32_t res = do_shift(cpu, type, dir, 1, 1, val);
                        ea_write(cpu, &ea, 1, res);
                    }
                }
            } else {
                int count_field = (op >> 9) & 7;
                int dir = (op >> 8) & 1;
                int size = (op >> 6) & 3;
                int reg_count = (op >> 5) & 1;
                int type = (op >> 3) & 3;
                int reg = op & 7;
                int count = reg_count ? (cpu->d[count_field] & 0x3F) : (count_field ? count_field : 8);
                uint32_t val = cpu->d[reg] & size_mask(size);
                uint32_t res = do_shift(cpu, type, dir, count, size, val);
                set_dreg(cpu, reg, size, res);
            }
            break;
        }

        default:
            m68k_exception(cpu, (line == 0xA) ? 10 : 11);
            break;
    }

    (void)op_pc;
}

void m68k_reset(void)
{
    M68K *cpu = &g_md.cpu;
    for (int i = 0; i < 8; i++) {
        cpu->d[i] = 0;
        cpu->a[i] = 0;
    }
    cpu->usp = 0;
    cpu->sr = 0x2700;
    cpu->a[7] = md_read32(0);
    cpu->pc = md_read32(4);
    cpu->stopped = 0;
    cpu->pending_irq = 0;
    cpu->cycles = 0;
    cpu->halted = 0;
    cpu->fault = 0;
    cpu->fault_vector = 0;
    cpu->fault_pc = 0;
    cpu->fault_opcode = 0;
}

void m68k_set_irq(int level)
{
    M68K *cpu = &g_md.cpu;
    if (level > cpu->pending_irq)
        cpu->pending_irq = level;
}


M68K_FAST_INLINE uint16_t fast_fetch16(M68K *cpu)
{
    uint16_t value = md_read16(cpu->pc);

    cpu->pc += 2;
    cpu->cycles += 4;
    return value;
}

M68K_FAST_INLINE uint32_t fast_fetch32(M68K *cpu)
{
    uint32_t hi = fast_fetch16(cpu);
    uint32_t lo = fast_fetch16(cpu);

    return (hi << 16) | lo;
}

M68K_FAST_INLINE int m68k_fast_move(M68K *cpu, uint16_t op)
{
    int line = (op >> 12) & 0xF;
    int size = (line == 1) ? 0 : ((line == 2) ? 2 : 1);
    int smode = (op >> 3) & 7;
    int sreg = op & 7;
    int dmode = (op >> 6) & 7;
    int dreg = (op >> 9) & 7;
    uint32_t mask = size_mask(size);
    uint32_t val = 0;
    uint32_t addr = 0;
    int step;

    if ((smode > 6) && !((smode == 7) && (sreg <= 4)))
        return 0;
    if ((dmode > 6) && !((dmode == 7) && (dreg <= 1)))
        return 0;
    if ((dmode == 1) && (size == 0))
        return 0;

    switch (smode) {
        case 0:
            val = cpu->d[sreg];
            break;
        case 1:
            val = cpu->a[sreg];
            break;
        case 2:
            addr = cpu->a[sreg];
            goto move_load;
        case 3:
            step = 1 << size;
            if ((size == 0) && (sreg == 7))
                step = 2;
            addr = cpu->a[sreg];
            cpu->a[sreg] += (uint32_t)step;
            goto move_load;
        case 4:
            step = 1 << size;
            if ((size == 0) && (sreg == 7))
                step = 2;
            cpu->a[sreg] -= (uint32_t)step;
            addr = cpu->a[sreg];
            goto move_load;
        case 5: {
            int16_t disp = (int16_t)fast_fetch16(cpu);

            addr = cpu->a[sreg] + (int32_t)disp;
            goto move_load;
        }
        case 6: {
            uint16_t ext = fast_fetch16(cpu);
            int32_t idx;
            int32_t disp = (int8_t)(ext & 0xFF);

            if (ext & 0x8000u)
                idx = (int32_t)cpu->a[(ext >> 12) & 7];
            else
                idx = (int32_t)cpu->d[(ext >> 12) & 7];
            if ((ext & 0x0800u) == 0)
                idx = (int16_t)idx;
            addr = cpu->a[sreg] + (uint32_t)(idx + disp);
            goto move_load;
        }
        default:
            if (sreg == 0) {
                addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
                goto move_load;
            }
            if (sreg == 1) {
                addr = fast_fetch32(cpu);
                goto move_load;
            }
            if (sreg == 2) {
                uint32_t base = cpu->pc;
                int16_t disp = (int16_t)fast_fetch16(cpu);

                addr = base + (int32_t)disp;
                goto move_load;
            }
            if (sreg == 3) {
                uint32_t base = cpu->pc;
                uint16_t ext = fast_fetch16(cpu);
                int32_t idx;
                int32_t disp = (int8_t)(ext & 0xFF);

                if (ext & 0x8000u)
                    idx = (int32_t)cpu->a[(ext >> 12) & 7];
                else
                    idx = (int32_t)cpu->d[(ext >> 12) & 7];
                if ((ext & 0x0800u) == 0)
                    idx = (int16_t)idx;
                addr = base + (uint32_t)(idx + disp);
                goto move_load;
            }
            if (size == 0)
                val = (uint32_t)fast_fetch16(cpu) & 0xFFu;
            else if (size == 1)
                val = fast_fetch16(cpu);
            else
                val = fast_fetch32(cpu);
            goto move_store;
    }
    val &= mask;
    goto move_store;

move_load:
    cpu->cycles += 4;
    if (size == 0)
        val = md_read8(addr);
    else if (size == 1)
        val = md_read16(addr);
    else
        val = md_read32(addr);
    val &= mask;

move_store:
    switch (dmode) {
        case 0:
            set_dreg(cpu, dreg, size, val);
            set_logic_flags(cpu, val, size);
            break;
        case 1:
            if (size == 1)
                cpu->a[dreg] = (uint32_t)(int32_t)(int16_t)val;
            else
                cpu->a[dreg] = val;
            break;
        case 2:
            addr = cpu->a[dreg];
            goto move_write;
        case 3:
            step = 1 << size;
            if ((size == 0) && (dreg == 7))
                step = 2;
            addr = cpu->a[dreg];
            cpu->a[dreg] += (uint32_t)step;
            goto move_write;
        case 4:
            step = 1 << size;
            if ((size == 0) && (dreg == 7))
                step = 2;
            cpu->a[dreg] -= (uint32_t)step;
            addr = cpu->a[dreg];
            goto move_write;
        case 5: {
            int16_t disp = (int16_t)fast_fetch16(cpu);

            addr = cpu->a[dreg] + (int32_t)disp;
            goto move_write;
        }
        case 6: {
            uint16_t ext = fast_fetch16(cpu);
            int32_t idx;
            int32_t disp = (int8_t)(ext & 0xFF);

            if (ext & 0x8000u)
                idx = (int32_t)cpu->a[(ext >> 12) & 7];
            else
                idx = (int32_t)cpu->d[(ext >> 12) & 7];
            if ((ext & 0x0800u) == 0)
                idx = (int16_t)idx;
            addr = cpu->a[dreg] + (uint32_t)(idx + disp);
            goto move_write;
        }
        default:
            if (dreg == 0)
                addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
            else
                addr = fast_fetch32(cpu);
            goto move_write;
    }
    return 1;

move_write:
    cpu->cycles += 4;
    if (size == 0)
        md_write8(addr, (uint8_t)val);
    else if (size == 1)
        md_write16(addr, (uint16_t)val);
    else
        md_write32(addr, val);
    set_logic_flags(cpu, val, size);
    return 1;
}


static int m68k_fast_ea_parse(M68K *cpu, int mode, int reg, int size, EA *ea)
{
    ea->kind = EA_MEM;
    ea->reg = reg;
    ea->addr = 0;
    ea->imm = 0;

    switch (mode) {
        case 0:
            ea->kind = EA_DN;
            return 1;
        case 1:
            ea->kind = EA_AN;
            ea->addr = cpu->a[reg];
            return 1;
        case 2:
            ea->addr = cpu->a[reg];
            return 1;
        case 3: {
            int step = 1 << size;

            if ((size == 0) && (reg == 7))
                step = 2;
            ea->addr = cpu->a[reg];
            cpu->a[reg] += (uint32_t)step;
            return 1;
        }
        case 4: {
            int step = 1 << size;

            if ((size == 0) && (reg == 7))
                step = 2;
            cpu->a[reg] -= (uint32_t)step;
            ea->addr = cpu->a[reg];
            return 1;
        }
        case 5: {
            int16_t disp = (int16_t)fast_fetch16(cpu);

            ea->addr = cpu->a[reg] + (int32_t)disp;
            return 1;
        }
        case 6: {
            uint16_t ext = fast_fetch16(cpu);
            int32_t idx;
            int32_t disp = (int8_t)(ext & 0xFF);

            if (ext & 0x8000u)
                idx = (int32_t)cpu->a[(ext >> 12) & 7];
            else
                idx = (int32_t)cpu->d[(ext >> 12) & 7];
            if ((ext & 0x0800u) == 0)
                idx = (int16_t)idx;
            ea->addr = cpu->a[reg] + (uint32_t)(idx + disp);
            return 1;
        }
        case 7:
            if (reg == 0) {
                ea->addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
                return 1;
            }
            if (reg == 1) {
                ea->addr = fast_fetch32(cpu);
                return 1;
            }
            if (reg == 2) {
                uint32_t base = cpu->pc;
                int16_t disp = (int16_t)fast_fetch16(cpu);

                ea->addr = base + (int32_t)disp;
                return 1;
            }
            if (reg == 3) {
                uint32_t base = cpu->pc;
                uint16_t ext = fast_fetch16(cpu);
                int32_t idx;
                int32_t disp = (int8_t)(ext & 0xFF);

                if (ext & 0x8000u)
                    idx = (int32_t)cpu->a[(ext >> 12) & 7];
                else
                    idx = (int32_t)cpu->d[(ext >> 12) & 7];
                if ((ext & 0x0800u) == 0)
                    idx = (int16_t)idx;
                ea->addr = base + (uint32_t)(idx + disp);
                return 1;
            }
            if (reg == 4) {
                ea->kind = EA_IMM;
                if (size == 0)
                    ea->imm = (uint32_t)fast_fetch16(cpu) & 0xFFu;
                else if (size == 1)
                    ea->imm = fast_fetch16(cpu);
                else
                    ea->imm = fast_fetch32(cpu);
                return 1;
            }
            return 0;
        default:
            return 0;
    }
}

static uint32_t m68k_fast_ea_get(M68K *cpu, const EA *ea, int size)
{
    uint32_t mask = size_mask(size);
    uint32_t value;

    switch (ea->kind) {
        case EA_DN:
            return cpu->d[ea->reg] & mask;
        case EA_AN:
            return cpu->a[ea->reg] & mask;
        case EA_IMM:
            return ea->imm & mask;
        default:
            cpu->cycles += 4;
            if (size == 0)
                value = md_read8(ea->addr);
            else if (size == 1)
                value = md_read16(ea->addr);
            else
                value = md_read32(ea->addr);
            return value & mask;
    }
}

static void m68k_fast_ea_put(M68K *cpu, const EA *ea, int size, uint32_t value)
{
    if (ea->kind == EA_DN) {
        set_dreg(cpu, ea->reg, size, value);
    } else if (ea->kind == EA_AN) {
        cpu->a[ea->reg] = value;
    } else {
        cpu->cycles += 4;
        if (size == 0)
            md_write8(ea->addr, (uint8_t)value);
        else if (size == 1)
            md_write16(ea->addr, (uint16_t)value);
        else
            md_write32(ea->addr, value);
    }
}

static int m68k_fast_lea(M68K *cpu, uint16_t op)
{
    int an = (op >> 9) & 7;
    int mode = (op >> 3) & 7;
    int reg = op & 7;

    switch (mode) {
        case 1:
        case 2:
            cpu->a[an] = cpu->a[reg];
            return 1;
        case 5: {
            int16_t disp = (int16_t)fast_fetch16(cpu);

            cpu->a[an] = cpu->a[reg] + (int32_t)disp;
            return 1;
        }
        case 6: {
            uint16_t ext = fast_fetch16(cpu);
            int32_t idx;
            int32_t disp = (int8_t)(ext & 0xFF);

            if (ext & 0x8000u)
                idx = (int32_t)cpu->a[(ext >> 12) & 7];
            else
                idx = (int32_t)cpu->d[(ext >> 12) & 7];
            if ((ext & 0x0800u) == 0)
                idx = (int16_t)idx;
            cpu->a[an] = cpu->a[reg] + (uint32_t)(idx + disp);
            return 1;
        }
        case 7:
            if (reg == 0) {
                int16_t disp = (int16_t)fast_fetch16(cpu);

                cpu->a[an] = (uint32_t)(int32_t)disp;
                return 1;
            }
            if (reg == 1) {
                cpu->a[an] = fast_fetch32(cpu);
                return 1;
            }
            if (reg == 2) {
                uint32_t base = cpu->pc;
                int16_t disp = (int16_t)fast_fetch16(cpu);

                cpu->a[an] = base + (int32_t)disp;
                return 1;
            }
            if (reg == 3) {
                uint32_t base = cpu->pc;
                uint16_t ext = fast_fetch16(cpu);
                int32_t idx;
                int32_t disp = (int8_t)(ext & 0xFF);

                if (ext & 0x8000u)
                    idx = (int32_t)cpu->a[(ext >> 12) & 7];
                else
                    idx = (int32_t)cpu->d[(ext >> 12) & 7];
                if ((ext & 0x0800u) == 0)
                    idx = (int16_t)idx;
                cpu->a[an] = base + (uint32_t)(idx + disp);
                return 1;
            }
            return 0;
        default:
            return 0;
    }
}

static int m68k_fast_imm(M68K *cpu, uint16_t op)
{
    int group = (op >> 9) & 7;
    int size = (op >> 6) & 3;
    int dn = op & 7;
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    int dsize;
    uint32_t imm;
    uint32_t mask;
    uint32_t dst;
    uint32_t res;
    EA ea;

    if ((op & 0x0100u) || ((op & 0xFE00u) == 0x0800u))
        return 0;
    if ((group == 4) || (group == 7))
        return 0;
    if (((op & 0x003Fu) == 0x003Cu) && ((group == 0) || (group == 1) || (group == 5)))
        return 0;
    if ((mode == 7) && (reg > 1))
        return 0;

    dsize = (size == 3) ? 2 : size;
    if (dsize == 0) {
        imm = (uint32_t)fast_fetch16(cpu) & 0xFFu;
    } else if (dsize == 1) {
        imm = fast_fetch16(cpu);
    } else {
        imm = fast_fetch32(cpu);
    }
    mask = size_mask(dsize);
    if (mode == 0) {
        dst = cpu->d[dn] & mask;
        switch (group) {
            case 0:
                res = dst | imm;
                set_dreg(cpu, dn, dsize, res);
                set_logic_flags(cpu, res, dsize);
                break;
            case 1:
                res = dst & imm;
                set_dreg(cpu, dn, dsize, res);
                set_logic_flags(cpu, res, dsize);
                break;
            case 2:
                res = sub_flags(cpu, dst, imm, 0, dsize, 0);
                set_dreg(cpu, dn, dsize, res);
                break;
            case 3:
                res = add_flags(cpu, dst, imm, 0, dsize, 0);
                set_dreg(cpu, dn, dsize, res);
                break;
            case 5:
                res = dst ^ imm;
                set_dreg(cpu, dn, dsize, res);
                set_logic_flags(cpu, res, dsize);
                break;
            default:
                cmp_flags(cpu, dst, imm, dsize);
                break;
        }
        return 1;
    }

    if (!m68k_fast_ea_parse(cpu, mode, reg, dsize, &ea))
        return 0;
    dst = m68k_fast_ea_get(cpu, &ea, dsize);
    switch (group) {
        case 0:
            res = dst | imm;
            m68k_fast_ea_put(cpu, &ea, dsize, res);
            set_logic_flags(cpu, res, dsize);
            break;
        case 1:
            res = dst & imm;
            m68k_fast_ea_put(cpu, &ea, dsize, res);
            set_logic_flags(cpu, res, dsize);
            break;
        case 2:
            res = sub_flags(cpu, dst, imm, 0, dsize, 0);
            m68k_fast_ea_put(cpu, &ea, dsize, res);
            break;
        case 3:
            res = add_flags(cpu, dst, imm, 0, dsize, 0);
            m68k_fast_ea_put(cpu, &ea, dsize, res);
            break;
        case 5:
            res = dst ^ imm;
            m68k_fast_ea_put(cpu, &ea, dsize, res);
            set_logic_flags(cpu, res, dsize);
            break;
        default:
            cmp_flags(cpu, dst, imm, dsize);
            break;
    }
    return 1;
}

static int m68k_fast_tst(M68K *cpu, uint16_t op)
{
    int size = (op >> 6) & 3;
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    uint32_t mask;
    uint32_t val;
    uint32_t addr;
    int direct_read = 0;
    int step;

    if (size == 3)
        return 0;
    mask = size_mask(size);

    switch (mode) {
        case 0:
            val = cpu->d[reg];
            break;
        case 1:
            val = cpu->a[reg];
            break;
        case 2:
            addr = cpu->a[reg];
            goto tst_load;
        case 3:
            step = 1 << size;
            if ((size == 0) && (reg == 7))
                step = 2;
            addr = cpu->a[reg];
            cpu->a[reg] += (uint32_t)step;
            goto tst_load;
        case 4:
            step = 1 << size;
            if ((size == 0) && (reg == 7))
                step = 2;
            cpu->a[reg] -= (uint32_t)step;
            addr = cpu->a[reg];
            goto tst_load;
        case 5: {
            int16_t disp = (int16_t)fast_fetch16(cpu);

            addr = cpu->a[reg] + (int32_t)disp;
            goto tst_load;
        }
        case 7:
            if (reg == 0) {
                addr = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
                goto tst_load;
            }
            if (reg == 1) {
                addr = fast_fetch32(cpu);
                cpu->cycles += 4;
                direct_read = 1;
                goto tst_load;
            }
            return 0;
        default:
            return 0;
    }
    val &= mask;
    goto tst_flags;

tst_load:
    if (!direct_read)
        cpu->cycles += 4;
    if (size == 0)
        val = md_read8(addr);
    else if (size == 1)
        val = md_read16(addr);
    else
        val = md_read32(addr);
    val &= mask;

tst_flags:
    set_nz(cpu, val, size);
    flag_set(cpu, FLAG_V, 0);
    flag_set(cpu, FLAG_C, 0);
    return 1;
}

static M68K_NOINLINE int m68k_fast_clr(M68K *cpu, uint16_t op)
{
    int size = (op >> 6) & 3;
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    EA ea;

    if (size == 3)
        return 0;
    if (!m68k_fast_ea_parse(cpu, mode, reg, size, &ea))
        return 0;
    (void)m68k_fast_ea_get(cpu, &ea, size);
    m68k_fast_ea_put(cpu, &ea, size, 0);
    flag_set(cpu, FLAG_N, 0);
    flag_set(cpu, FLAG_Z, 1);
    flag_set(cpu, FLAG_V, 0);
    flag_set(cpu, FLAG_C, 0);
    return 1;
}

static int m68k_fast_unary_dn(M68K *cpu, uint16_t op)
{
    int opk = (op >> 9) & 3;
    int size = (op >> 6) & 3;
    int reg = op & 7;
    uint32_t mask;
    uint32_t val;
    uint32_t res;

    if (size == 3)
        return 0;
    if (op & 0x0038u)
        return 0;
    mask = size_mask(size);
    val = cpu->d[reg] & mask;

    if (opk == 0) {
        res = sub_flags(cpu, 0, val, (uint32_t)flag_get(cpu, FLAG_X), size, 1);
        set_dreg(cpu, reg, size, res);
    } else if (opk == 1) {
        set_dreg(cpu, reg, size, 0);
        flag_set(cpu, FLAG_N, 0);
        flag_set(cpu, FLAG_Z, 1);
        flag_set(cpu, FLAG_V, 0);
        flag_set(cpu, FLAG_C, 0);
    } else if (opk == 2) {
        res = sub_flags(cpu, 0, val, 0, size, 0);
        set_dreg(cpu, reg, size, res);
    } else {
        res = (~val) & mask;
        set_dreg(cpu, reg, size, res);
        set_logic_flags(cpu, res, size);
    }
    return 1;
}

M68K_FAST_INLINE int m68k_fast_alu(M68K *cpu, uint16_t op)
{
    int line = (op >> 12) & 0xF;
    int reg = (op >> 9) & 7;
    int opmode = (op >> 6) & 7;
    int mode = (op >> 3) & 7;
    int sreg = op & 7;
    uint32_t mask;
    uint32_t src;
    uint32_t dst;
    uint32_t res;
    int size;
    EA ea;

    if ((line == 8) || (line == 0xC)) {
        int is_and = (line == 0xC);

        if (is_and && (((op & 0xF1F8u) == 0xC140u) || ((op & 0xF1F8u) == 0xC148u) ||
                       ((op & 0xF1F8u) == 0xC188u)))
            return 0;
        if ((opmode == 3) || (opmode == 7))
            return 0;
        if (opmode < 4) {
            size = opmode;
            mask = size_mask(size);
            if (mode != 0) {
                if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
                    return 0;
                src = m68k_fast_ea_get(cpu, &ea, size);
            } else {
                src = cpu->d[sreg] & mask;
            }
            dst = cpu->d[reg] & mask;
            res = is_and ? (dst & src) : (dst | src);
            set_dreg(cpu, reg, size, res);
            set_logic_flags(cpu, res, size);
            return 1;
        }
        if ((opmode == 4) && (mode <= 1))
            return 0;
        size = opmode - 4;
        mask = size_mask(size);
        if (mode == 0) {
            src = cpu->d[reg] & mask;
            dst = cpu->d[sreg] & mask;
            res = is_and ? (dst & src) : (dst | src);
            set_dreg(cpu, sreg, size, res);
            set_logic_flags(cpu, res, size);
            return 1;
        }
        if ((mode == 7) && (sreg == 4))
            return 0;
        if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
            return 0;
        src = cpu->d[reg] & mask;
        dst = m68k_fast_ea_get(cpu, &ea, size);
        res = is_and ? (dst & src) : (dst | src);
        m68k_fast_ea_put(cpu, &ea, size, res);
        set_logic_flags(cpu, res, size);
        return 1;
    }
    if ((line == 9) || (line == 0xD)) {
        int is_sub = (line == 9);

        if ((opmode == 3) || (opmode == 7)) {
            size = (opmode == 3) ? 1 : 2;
            mask = size_mask(size);
            if (mode == 0) {
                src = cpu->d[sreg] & mask;
            } else if (mode == 1) {
                src = cpu->a[sreg] & mask;
            } else {
                if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
                    return 0;
                src = m68k_fast_ea_get(cpu, &ea, size);
            }
            if (size == 1)
                src = (uint32_t)(int32_t)(int16_t)src;
            if (is_sub)
                cpu->a[reg] -= src;
            else
                cpu->a[reg] += src;
            return 1;
        }
        if (opmode <= 2) {
            size = opmode;
            mask = size_mask(size);
            if (mode == 0) {
                src = cpu->d[sreg] & mask;
            } else if (mode == 1) {
                src = cpu->a[sreg] & mask;
            } else {
                if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
                    return 0;
                src = m68k_fast_ea_get(cpu, &ea, size);
            }
            dst = cpu->d[reg] & mask;
            res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
            set_dreg(cpu, reg, size, res);
            return 1;
        }
        size = opmode - 4;
        if ((mode == 0) || (mode == 1))
            return 0;
        if ((mode == 7) && (sreg == 4))
            return 0;
        mask = size_mask(size);
        if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
            return 0;
        src = cpu->d[reg] & mask;
        dst = m68k_fast_ea_get(cpu, &ea, size);
        res = is_sub ? sub_flags(cpu, dst, src, 0, size, 0) : add_flags(cpu, dst, src, 0, size, 0);
        m68k_fast_ea_put(cpu, &ea, size, res);
        return 1;
    }
    if (line != 0xB)
        return 0;

    if ((opmode == 3) || (opmode == 7)) {
        size = (opmode == 3) ? 1 : 2;
        mask = size_mask(size);
        if (mode == 0) {
            src = cpu->d[sreg] & mask;
        } else if (mode == 1) {
            src = cpu->a[sreg] & mask;
        } else {
            if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
                return 0;
            src = m68k_fast_ea_get(cpu, &ea, size);
        }
        if (size == 1)
            src = (uint32_t)(int32_t)(int16_t)src;
        cmp_flags(cpu, cpu->a[reg], src, 2);
        return 1;
    }
    if (opmode <= 2) {
        size = opmode;
        mask = size_mask(size);
        if (mode == 0) {
            src = cpu->d[sreg] & mask;
            dst = cpu->d[reg] & mask;
            cmp_flags(cpu, dst, src, size);
            return 1;
        }
        if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
            return 0;
        src = m68k_fast_ea_get(cpu, &ea, size);
        dst = cpu->d[reg] & mask;
        cmp_flags(cpu, dst, src, size);
        return 1;
    }
    size = opmode - 4;
    if (mode == 1)
        return 0;
    mask = size_mask(size);
    if (mode == 0) {
        src = cpu->d[reg] & mask;
        dst = cpu->d[sreg] & mask;
        res = dst ^ src;
        set_dreg(cpu, sreg, size, res);
        set_logic_flags(cpu, res, size);
        return 1;
    }
    if ((mode == 7) && (sreg == 4))
        return 0;
    if (!m68k_fast_ea_parse(cpu, mode, sreg, size, &ea))
        return 0;
    src = cpu->d[reg] & mask;
    dst = m68k_fast_ea_get(cpu, &ea, size);
    res = dst ^ src;
    m68k_fast_ea_put(cpu, &ea, size, res);
    set_logic_flags(cpu, res, size);
    return 1;
}

static int m68k_fast_bit(M68K *cpu, uint16_t op, int dynamic)
{
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    int op_type = (op >> 6) & 3;
    int is_dn = (mode == 0);
    uint32_t bit;
    uint32_t bit_mask;
    uint32_t val;
    int old_bit;
    EA ea;

    if ((mode == 7) && (reg > 1))
        return 0;
    if (dynamic)
        bit = cpu->d[(op >> 9) & 7];
    else
        bit = fast_fetch16(cpu);
    if (is_dn) {
        bit &= 31u;
        bit_mask = 1u << bit;
        val = cpu->d[reg];
        old_bit = (val & bit_mask) != 0;
        flag_set(cpu, FLAG_Z, !old_bit);
        if (op_type == 1)
            val ^= bit_mask;
        else if (op_type == 2)
            val &= ~bit_mask;
        else if (op_type == 3)
            val |= bit_mask;
        if (op_type != 0)
            cpu->d[reg] = val;
        return 1;
    }

    bit &= 7u;
    bit_mask = 1u << bit;
    if (!m68k_fast_ea_parse(cpu, mode, reg, 0, &ea))
        return 0;
    val = m68k_fast_ea_get(cpu, &ea, 0);
    old_bit = (val & bit_mask) != 0;
    flag_set(cpu, FLAG_Z, !old_bit);
    if (op_type == 1)
        val ^= bit_mask;
    else if (op_type == 2)
        val &= ~bit_mask;
    else if (op_type == 3)
        val |= bit_mask;
    if (op_type != 0)
        m68k_fast_ea_put(cpu, &ea, 0, val);
    return 1;
}

static int m68k_fast_addq(M68K *cpu, uint16_t op)
{
    int size = (op >> 6) & 3;
    int data = (op >> 9) & 7;
    int sub = (op >> 8) & 1;
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    uint32_t dst;
    uint32_t res;
    EA ea;

    if (size == 3)
        return 0;
    if (data == 0)
        data = 8;
    if (mode == 1) {
        if (sub)
            cpu->a[reg] -= (uint32_t)data;
        else
            cpu->a[reg] += (uint32_t)data;
        return 1;
    }
    if (mode == 0) {
        dst = cpu->d[reg] & size_mask(size);
        res = sub ? sub_flags(cpu, dst, (uint32_t)data, 0, size, 0) : add_flags(cpu, dst, (uint32_t)data, 0, size, 0);
        set_dreg(cpu, reg, size, res);
        return 1;
    }
    if ((mode == 7) && (reg > 1))
        return 0;
    if (!m68k_fast_ea_parse(cpu, mode, reg, size, &ea))
        return 0;
    dst = m68k_fast_ea_get(cpu, &ea, size);
    res = sub ? sub_flags(cpu, dst, (uint32_t)data, 0, size, 0) : add_flags(cpu, dst, (uint32_t)data, 0, size, 0);
    m68k_fast_ea_put(cpu, &ea, size, res);
    return 1;
}

static int m68k_fast_scc(M68K *cpu, uint16_t op)
{
    int cc = (op >> 8) & 0xF;
    int mode = (op >> 3) & 7;
    int reg = op & 7;
    EA ea;

    if (mode == 0) {
        uint32_t v = m68k_cond_fast(cpu, cc) ? 0xFFu : 0u;

        cpu->d[reg] = (cpu->d[reg] & 0xFFFFFF00u) | v;
        return 1;
    }
    if ((mode == 7) && (reg > 1))
        return 0;
    if (!m68k_fast_ea_parse(cpu, mode, reg, 0, &ea))
        return 0;
    {
        uint32_t v = m68k_cond_fast(cpu, cc) ? 0xFFu : 0u;

        m68k_fast_ea_put(cpu, &ea, 0, v);
    }
    return 1;
}

static int m68k_fast_shift_dn(M68K *cpu, uint16_t op)
{
    int count_field;
    int dir;
    int size;
    int reg_count;
    int type;
    int reg;
    int count;
    uint32_t val;
    uint32_t res;

    if ((op & 0x00C0u) == 0x00C0u)
        return 0;
    count_field = (op >> 9) & 7;
    dir = (op >> 8) & 1;
    size = (op >> 6) & 3;
    reg_count = (op >> 5) & 1;
    type = (op >> 3) & 3;
    reg = op & 7;
    if (size == 3)
        return 0;
    count = reg_count ? (int)(cpu->d[count_field] & 0x3Fu) : (count_field ? count_field : 8);
    val = cpu->d[reg] & size_mask(size);
    res = do_shift(cpu, type, dir, count, size, val);
    set_dreg(cpu, reg, size, res);
    return 1;
}


static int m68k_fast_jump_target(M68K *cpu, uint16_t op, uint32_t *target)
{
    int mode = (op >> 3) & 7;
    int reg = op & 7;

    if (mode == 2) {
        *target = cpu->a[reg];
        return 1;
    }
    if (mode == 5) {
        int16_t disp = (int16_t)fast_fetch16(cpu);

        *target = cpu->a[reg] + (int32_t)disp;
        return 1;
    }
    if (mode == 6) {
        uint16_t ext = fast_fetch16(cpu);
        int32_t idx;
        int32_t disp = (int8_t)(ext & 0xFF);

        if (ext & 0x8000u)
            idx = (int32_t)cpu->a[(ext >> 12) & 7];
        else
            idx = (int32_t)cpu->d[(ext >> 12) & 7];
        if ((ext & 0x0800u) == 0)
            idx = (int16_t)idx;
        *target = cpu->a[reg] + (uint32_t)(idx + disp);
        return 1;
    }
    if (mode == 7) {
        if (reg == 0) {
            *target = (uint32_t)(int32_t)(int16_t)fast_fetch16(cpu);
            return 1;
        }
        if (reg == 1) {
            *target = fast_fetch32(cpu);
            return 1;
        }
        if (reg == 2) {
            uint32_t base = cpu->pc;
            int16_t disp = (int16_t)fast_fetch16(cpu);

            *target = base + (int32_t)disp;
            return 1;
        }
        if (reg == 3) {
            uint32_t base = cpu->pc;
            uint16_t ext = fast_fetch16(cpu);
            int32_t idx;
            int32_t disp = (int8_t)(ext & 0xFF);

            if (ext & 0x8000u)
                idx = (int32_t)cpu->a[(ext >> 12) & 7];
            else
                idx = (int32_t)cpu->d[(ext >> 12) & 7];
            if ((ext & 0x0800u) == 0)
                idx = (int16_t)idx;
            *target = base + (uint32_t)(idx + disp);
            return 1;
        }
        return 0;
    }
    return 0;
}


/* Fast-forward the common 68k "main loop waiting on a RAM flag" pattern:
 *   loop:
 *     MOVE.W #imm,SR
 *     JSR    sub
 *     BRA.S  loop
 *   sub:
 *     MOVE.W (addr).W,D0
 *     BEQ    rts
 *     ...
 *   rts:
 *     RTS
 * While the word at addr is zero each iteration only reloads SR/PC/D0 and
 * writes an unchanged return address to the stack, so N iterations can be
 * applied at once (72 cycles each in our cycle accounting). */
static int m68k_fast_sr_jsr_idle_loop(M68K *cpu, int max_cycles, uint32_t pc)
{
    uint16_t imm, opjsr, bra, br, ext_addr;
    uint32_t new_sr, target, rts, addr, val, retpc;
    int32_t disp;
    int rem, n;

    imm = md_read16(pc + 2);
    new_sr = imm & 0xA71Fu;
    opjsr = md_read16(pc + 4);
    if (opjsr != 0x4EB9u) /* JSR abs.l */
        return 0;
    target = md_read32(pc + 6) & 0xFFFFFFu;
    bra = md_read16(pc + 10);
    if ((bra & 0xFF00u) != 0x6000u) /* BRA.S */
        return 0;
    if (((pc + 12 + (int32_t)(int8_t)(bra & 0xFFu)) & 0xFFFFFFu) != (pc & 0xFFFFFFu))
        return 0;
    if ((target >= 0x400000u) && (target < 0xE00000u))
        return 0;                     /* only check code in ROM or work RAM */
    if (md_read16(target) != 0x3038u) /* MOVE.W (abs.w).W,D0 */
        return 0;
    ext_addr = md_read16(target + 2);
    addr = (uint32_t)(int32_t)(int16_t)ext_addr;
    if ((addr & 0xFFFFFFu) < 0xE00000u)
        return 0; /* require work RAM so the poll has no I/O side effects */
    br = md_read16(target + 4);
    if ((br & 0xFF00u) != 0x6700u) /* BEQ */
        return 0;
    if ((br & 0xFFu) != 0) {
        disp = (int32_t)(int8_t)(br & 0xFFu);
        rts = (target + 6 + (uint32_t)disp) & 0xFFFFFFu;
    } else {
        disp = (int32_t)(int16_t)md_read16(target + 6);
        rts = (target + 6 + (uint32_t)disp) & 0xFFFFFFu;
    }
    if (md_read16(rts) != 0x4E75u) /* RTS */
        return 0;
    val = md_read16(addr);
    if (val != 0)
        return 0;

    rem = max_cycles - cpu->cycles;
    n = (rem + 71) / 72;
    if (n <= 0)
        return 0;
    /* Writing the SR could make a pending interrupt deliverable; in that case
     * let the normal loop execute this iteration and take the IRQ. */
    if (cpu->pending_irq > (int)((new_sr >> 8) & 7u))
        return 0;
    /* Entering the loop's SR state (handles S-bit stack swap once). */
    m68k_set_sr(cpu, new_sr);
    /* JSR pushes op_pc+10, which is the BRA.S target; RTS restores A7 each
     * iteration, so a single identical write leaves the same final memory. */
    retpc = (pc + 10) & 0xFFFFFFu;
    md_write32(cpu->a[7] - 4, retpc);
    /* MOVE.W (addr).W,D0 with a zero word: low word cleared, N=Z? Z=1,V=0,C=0 */
    cpu->d[0] &= 0xFFFF0000u;
    set_logic_flags(cpu, 0, 1);
    cpu->cycles += n * 72;
    cpu->pc = pc;
    return 1;
}

/* Fast-forward tight 68k idle loops of the form:
 *   ROL.W (addrA).L
 *   TST.W (addrB).L
 *   BMI.S ...
 *   BRA.S   (back to ROL.W)
 * While bit 15 of addrB stays clear this loop only rotates addrA once per
 * iteration, so we can apply N rotations at once (N modulo 16 matters) and
 * advance the cycle counter exactly, preserving all architectural state. */
static int m68k_fast_idle_loop(M68K *cpu, int max_cycles, uint32_t pc)
{
    uint16_t op1, op2, op3;
    uint32_t addrA, addrB;
    uint16_t valA, valB;
    int rem, n, rot;

    addrA = md_read32(pc + 2) & 0xFFFFFFu;
    if (addrA < 0xE00000u)
        return 0;
    op1 = md_read16(pc + 6);
    if (op1 != 0x4A79u)
        return 0;
    addrB = md_read32(pc + 8) & 0xFFFFFFu;
    if (addrB < 0xE00000u)
        return 0;
    op2 = md_read16(pc + 12);
    if ((op2 & 0xFF00u) != 0x6B00u) /* BMI.S when bit 15 is set */
        return 0;
    op3 = md_read16(pc + 14);
    if ((op3 & 0xFF00u) != 0x6000u) /* BRA.S back to this instruction */
        return 0;
    if (((pc + 16 + (int32_t)(int8_t)(op3 & 0xFFu)) & 0xFFFFFFu) != (pc & 0xFFFFFFu))
        return 0;

    valB = md_read16(addrB);
    if (valB & 0x8000u)
        return 0;

    rem = max_cycles - cpu->cycles;
    /* One complete iteration (4 fetch/execute slots) costs 60 cycles in our
     * cycle accounting; the BRA at offset 52 must start before the limit. */
    n = (rem + 7) / 60;
    if (n <= 0)
        return 0;

    valA = md_read16(addrA);
    rot = n & 15;
    if (rot)
        valA = (uint16_t)((valA << rot) | (valA >> (16 - rot)));
    md_write16(addrA, valA);
    cpu->cycles += n * 60;
    set_nz(cpu, valB, 1);
    flag_set(cpu, FLAG_V, 0);
    flag_set(cpu, FLAG_C, 0);
    cpu->pc = pc;
    return 1;
}

/* Fast-forward tight 68k wait loops of the form:
 *   MOVE.L (addr).W, Dn
 *   BEQ.S  back to MOVE.L
 * The operand is read from work RAM, which cannot change within one
 * m68k_run() slice, so repeated iterations have identical register/flag
 * effects and only consume 24 cycles (16 for MOVE.L abs.W, 8 for Bcc.S).
 * This matches the generic dispatcher's instruction-boundary behaviour:
 * if the slice ends after the MOVE.L, PC stops on the branch. */
static int m68k_fast_move_wait_loop(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    uint16_t branch;
    int reg, cc, is_long_move, abs_long, movelen, movecost, iter;
    int32_t disp;
    uint32_t addr;
    uint32_t val;
    int rem, q, r2, after_move;
    uint16_t kind = op & 0xF1FFu;

    if (kind == 0x2038u) {
        is_long_move = 1;
        abs_long = 0;
        movelen = 4;
        movecost = 16;
    } else if (kind == 0x3038u) {
        is_long_move = 0;
        abs_long = 0;
        movelen = 4;
        movecost = 16;
    } else if (kind == 0x3039u) {
        is_long_move = 0;
        abs_long = 1;
        movelen = 6;
        movecost = 20;
    } else {
        return 0;
    }
    reg = (op >> 9) & 7;
    branch = md_read16(pc + (uint32_t)movelen);
    if ((branch & 0xF000u) != 0x6000u)
        return 0;
    cc = (branch >> 8) & 0xF;
    if ((cc == 1) || ((branch & 0xFFu) == 0))
        return 0;
    disp = (int8_t)(branch & 0xFFu);
    if (((pc + (uint32_t)movelen + 2u + (uint32_t)disp) & 0xFFFFFFu) != (pc & 0xFFFFFFu))
        return 0;
    addr = abs_long ? (md_read32(pc + 2) & 0xFFFFFFu) : (uint32_t)(int32_t)(int16_t)md_read16(pc + 2);
    if ((addr & 0xFFFFFFu) < 0xE00000u)
        return 0;
    if (is_long_move) {
        val = md_read32(addr);
        cpu->d[reg] = val;
        set_logic_flags(cpu, val, 2);
    } else {
        val = md_read16(addr) & 0xFFFFu;
        set_dreg(cpu, reg, 1, val);
        set_logic_flags(cpu, val, 1);
    }
    if (!((cc == 0) || m68k_cond_fast(cpu, cc)))
        return 0;

    rem = max_cycles - cpu->cycles;
    if (rem <= 0)
        return 0;
    iter = movecost + 8;
    q = (rem - 1) / iter;
    r2 = (rem - 1) % iter;
    after_move = (r2 <= (movecost - 1));
    cpu->cycles += q * iter + (after_move ? movecost : iter);
    cpu->pc = after_move ? (pc + (uint32_t)movelen) : pc;
    return 1;
}

/* Fast-forward tight 68k wait loops of the form:
 *   loop:
 *     CMP.W/L (addr).W/L, Dn
 *     BEQ.S loop
 * Called after the dispatcher has added 8 cycles for the CMP opcode fetch
 * and advanced PC past it. The operand is read from work RAM, which cannot
 * change within one m68k_run() slice; while it equals Dn the BEQ always loops
 * with identical flags. After the 8-cycle dispatch, a CMP.W (abs.W)
 * completes with 4 more cycles (extension word) and a CMP to an (abs).L
 * operand with 12 more (8 for the long address + 4 for the read, exactly
 * like m68k_fast_alu()); BEQ.S costs 8 cycles. Per-iteration totals are
 * therefore 20 cycles for (abs).W and 28 cycles for (abs).L. */
static int m68k_fast_cmp_wait_loop(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    uint16_t branch;
    int reg, abs_long, size;
    int32_t disp;
    uint32_t addr;
    uint32_t val;
    uint32_t mask;
    int rem, pairs, r, iter, bpos, cmp_cost;

    reg = (op >> 9) & 7;
    abs_long = ((op >> 3) & 7u) == 7u && (op & 7u) == 1u;
    if (abs_long) {
        branch = md_read16(pc + 6);
        size = (op >> 6) & 3;
    } else {
        branch = md_read16(pc + 4);
        size = 1;
    }
    if ((branch & 0xFF00u) != 0x6700u)
        return 0;
    if ((branch & 0xFFu) == 0)
        return 0;
    disp = (int8_t)(branch & 0xFFu);
    bpos = abs_long ? 6 : 4;
    if (((pc + (uint32_t)bpos + 2 + (uint32_t)disp) & 0xFFFFFFu) != (pc & 0xFFFFFFu))
        return 0;
    if (abs_long)
        addr = md_read32(pc + 2);
    else
        addr = (uint32_t)(int32_t)(int16_t)md_read16(pc + 2);
    if ((addr & 0xFFFFFFu) < 0xE00000u)
        return 0;
    mask = (size == 2) ? 0xFFFFFFFFu : 0xFFFFu;
    if (size == 2)
        val = md_read32(addr);
    else
        val = md_read16(addr);
    if (val != (cpu->d[reg] & mask))
        return 0;

    cmp_flags(cpu, cpu->d[reg] & mask, val, size);
    /* Complete the CMP: the dispatcher already charged the 8-cycle opcode
     * fetch, so add the extension words (8 for (abs).L, 4 for (abs).W)
     * plus the 4-cycle operand read for the long address, matching
     * m68k_fast_alu(). */
    cmp_cost = abs_long ? 12 : 4;
    iter = abs_long ? 28 : 20;
    cpu->cycles += cmp_cost;
    cpu->pc = pc + (uint32_t)bpos;
    rem = max_cycles - cpu->cycles;
    if (rem <= 0)
        return 1;
    pairs = rem / iter;
    r = rem % iter;
    if (r == 0) {
        cpu->cycles += pairs * iter;
        cpu->pc = pc + (uint32_t)bpos;
    } else if (r <= 8) {
        cpu->cycles += pairs * iter + 8;
        cpu->pc = pc;
    } else {
        cpu->cycles += pairs * iter + iter;
        cpu->pc = pc + (uint32_t)bpos;
    }
    return 1;
}

/* Fast-forward tight 68k polling loops of the form:
 *   TST.B/W (addr).W/L
 *   Bcc.S   back to the TST
 * The loop cannot observe asynchronous changes within one m68k_run slice;
 * while the tested value keeps the branch condition true it always loops.
 * An (abs).W iteration costs 20 cycles as before; an (abs).L iteration
 * costs 28 cycles (TST 8 dispatch + 8 extension + 4 read, branch 8),
 * matching the generic dispatcher's charge for that form, and only whole
 * iterations whose branch still fits the slice budget are charged - the
 * remainder is left to the normal dispatcher so the exit state matches
 * exactly. */
static int m68k_fast_tst_poll_loop(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    uint16_t branch;
    uint32_t addr;
    uint32_t val;
    int rem, n, cc, size, abs_long;

    abs_long = (op & 7u) == 1u;
    size = (op >> 6) & 3;
    if (abs_long) {
        addr = md_read32(pc + 2) & 0xFFFFFFu;
        branch = md_read16(pc + 6);
    } else {
        addr = (uint32_t)(int32_t)(int16_t)md_read16(pc + 2) & 0xFFFFFFu;
        branch = md_read16(pc + 4);
    }
    if (addr < 0xE00000u)
        return 0;
    cc = (branch >> 8) & 0xF;
    if ((cc == 1) || ((branch & 0xFFu) == 0))
        return 0;
    if ((((pc + (abs_long ? 8 : 6) + (int32_t)(int8_t)(branch & 0xFFu)) & 0xFFFFFFu)) != (pc & 0xFFFFFFu))
        return 0;

    if (size == 0)
        val = md_read8(addr);
    else
        val = md_read16(addr);
    set_nz(cpu, val, size);
    flag_set(cpu, FLAG_V, 0);
    flag_set(cpu, FLAG_C, 0);
    if (!((cc == 0) || m68k_cond_fast(cpu, cc)))
        return 0;

    rem = max_cycles - cpu->cycles;
    if (rem <= 0)
        return 0;
    if (!abs_long) {
        n = (rem + 7) / 20;
        if (n <= 0)
            return 0;
        cpu->cycles += n * 20;
    } else {
        if (rem < 21)
            return 0;
        n = (rem - 21) / 28 + 1;
        cpu->cycles += n * 28;
    }
    cpu->pc = pc;
    return 1;
}

/* Fast-forward tight 68k NOP/DBF delay loops:
 *   NOP
 *   DBF Dn, back to NOP
 * Each taken iteration costs 20 cycles and decrements Dn once. */
static int m68k_fast_nop_dbf_loop(M68K *cpu, int max_cycles, uint32_t pc)
{
    uint16_t op, disp;
    uint32_t val, n;
    int reg, rem, fit;

    op = md_read16(pc + 2);
    if ((op & 0xFFF8u) != 0x51C8u)
        return 0;
    disp = md_read16(pc + 4);
    if (disp != 0xFFFCu)
        return 0;
    reg = op & 7;
    val = cpu->d[reg] & 0xFFFFu;
    if (val == 0)
        return 0;

    rem = max_cycles - cpu->cycles;
    fit = (rem + 11) / 20;
    if (fit <= 0)
        return 0;
    n = (val < (uint32_t)fit) ? val : (uint32_t)fit;
    cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | ((val - n) & 0xFFFFu);
    cpu->cycles += (int)n * 20;
    cpu->pc = pc;
    return 1;
}

/* Fast-forward tight 68k delay loops made of a single self-branching DBF:
 *   loop:
 *     DBF Dn, loop          (displacement -2, target is the DBF itself)
 * DBF never touches the flags and nothing else runs within one m68k_run()
 * slice, so the loop is pure delay: every taken iteration costs 12 cycles
 * (8 dispatch + 4 displacement fetch) and decrements Dn once. The final
 * iteration, which wraps Dn to 0xFFFF and falls through, is left to the
 * normal dispatcher so the exit state matches exactly. */
static int m68k_fast_dbf_self_loop(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    uint16_t disp;
    uint32_t val;
    int reg, rem, fit, n;

    if ((op & 0xFFF8u) != 0x51C8u)
        return 0;
    disp = md_read16(pc + 2);
    if (disp != 0xFFFEu)
        return 0;
    reg = op & 7;
    val = cpu->d[reg] & 0xFFFFu;
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 0)
        return 0;
    /* Number of taken iterations that fit before the slice budget runs out:
     * iteration k starts while cycles + 12*(k-1) < max_cycles. */
    fit = (rem + 11) / 12;
    n = (val < (uint32_t)fit) ? (int)val : fit;
    cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | ((val - (uint32_t)n) & 0xFFFFu);
    cpu->cycles += n * 12;
    cpu->pc = pc;
    return 1;
}

/* Fast-forward tight CLR.L (An)+ / DBRA loops used to clear large RAM
 * buffers. Each taken iteration costs 16 (CLR) + 12 (DBRA) = 28 cycles. */
static M68K_NOINLINE int m68k_fast_clr_dbf_loop(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    int reg = op & 7;
    uint16_t dbf = md_read16(pc + 2);
    int dreg, val, rem, fit, n;
    uint32_t addr;

    if ((dbf & 0xFFF8u) != 0x51C8u)
        return 0;
    if (md_read16(pc + 4) != 0xFFFCu)
        return 0;
    dreg = dbf & 7;
    val = (int)(cpu->d[dreg] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 16)
        return 0;
    fit = (rem + 11) / 28;
    if (fit <= 0)
        return 0;
    n = (val < fit) ? val : fit;
    addr = cpu->a[reg];
    for (int i = 0; i < n; i++) {
        md_write32(addr, 0);
        addr += 4;
    }
    cpu->a[reg] = addr;
    cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 28;
    cpu->pc = pc;
    return 1;
}

/* Fast-forward MOVE.W (An)+, (abs.L) / DBRA loops, typically streaming
 * words from RAM to the VDP data port. 24 + 12 = 36 cycles per iteration. */
static M68K_NOINLINE int m68k_fast_movew_postinc_abs_dbf(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    int areg = op & 7;
    uint32_t dst = md_read32(pc + 2) & 0xFFFFFFu;
    uint16_t dbf = md_read16(pc + 6);
    int dreg, val, rem, fit, n;
    uint16_t last = 0;

    if ((dbf & 0xFFF8u) != 0x51C8u)
        return 0;
    if (md_read16(pc + 8) != 0xFFF8u)
        return 0;
    dreg = dbf & 7;
    val = (int)(cpu->d[dreg] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 24)
        return 0;
    fit = (rem + 11) / 36;
    if (fit <= 0)
        return 0;
    n = (val < fit) ? val : fit;
    for (int i = 0; i < n; i++) {
        uint32_t addr = cpu->a[areg];

        last = md_read16(addr);
        cpu->a[areg] = addr + 2;
        md_write16(dst, last);
    }
    cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 36;
    cpu->pc = pc;
    set_logic_flags(cpu, last, 1);
    return 1;
}

/* Fast-forward MOVE.W Dn, (abs.L) / DBRA fill loops (20 + 12 = 32 cycles). */
static M68K_NOINLINE int m68k_fast_movew_dn_abs_dbf(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    int sreg = op & 7;
    uint32_t dst = md_read32(pc + 2) & 0xFFFFFFu;
    uint16_t dbf = md_read16(pc + 6);
    int dreg, val, rem, fit, n;
    uint16_t word;

    if ((dbf & 0xFFF8u) != 0x51C8u)
        return 0;
    if (md_read16(pc + 8) != 0xFFF8u)
        return 0;
    dreg = dbf & 7;
    if (sreg == dreg)
        return 0;
    val = (int)(cpu->d[dreg] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 20)
        return 0;
    fit = (rem + 11) / 32;
    if (fit <= 0)
        return 0;
    word = (uint16_t)(cpu->d[sreg] & 0xFFFFu);
    n = (val < fit) ? val : fit;
    for (int i = 0; i < n; i++)
        md_write16(dst, word);
    cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 32;
    cpu->pc = pc;
    set_logic_flags(cpu, word, 1);
    return 1;
}

/* Fast-forward MOVE.W (An)+,Dm / MOVE.W Dm,(abs.L) / DBRA loops used to
 * stream VDP data. 12 + 20 + 12 = 44 cycles per iteration. */
static M68K_NOINLINE int m68k_fast_movew_copy_abs_dbf(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    int areg = op & 7;
    int dm = (op >> 9) & 7;
    uint16_t op2 = md_read16(pc + 2);
    uint16_t dbf = md_read16(pc + 8);
    uint32_t dst;
    int dreg, val, rem, fit, n;
    uint16_t last = 0;

    if ((op2 & 0xFFF8u) != 0x33C0u)
        return 0;
    if ((int)(op2 & 7) != dm)
        return 0;
    if ((dbf & 0xFFF8u) != 0x51C8u)
        return 0;
    if (md_read16(pc + 10) != 0xFFF6u)
        return 0;
    dreg = dbf & 7;
    if (dreg == dm)
        return 0;
    val = (int)(cpu->d[dreg] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 32)
        return 0;
    fit = (rem + 11) / 44;
    if (fit <= 0)
        return 0;
    dst = md_read32(pc + 4) & 0xFFFFFFu;
    n = (val < fit) ? val : fit;
    for (int i = 0; i < n; i++) {
        uint32_t addr = cpu->a[areg];

        last = md_read16(addr);
        cpu->a[areg] = addr + 2;
        md_write16(dst, last);
    }
    cpu->d[dm] = (cpu->d[dm] & 0xFFFF0000u) | (uint32_t)last;
    cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 44;
    cpu->pc = pc;
    set_logic_flags(cpu, last, 1);
    return 1;
}

/* Fast-forward the compact sprite-list builder loop at the common
 * MOVE.L (A5)+,D6 / ADD.W D5,D6 / MOVE.W D6,(A2) / ADDQ.W #6,A2 /
 * SWAP D6 / ADD.W D4,D6 / MOVE.W D6,(A2)+ / DBRA D7,loop sequence. */
static M68K_NOINLINE int m68k_fast_sprite_pair_dbf(M68K *cpu, int max_cycles, uint32_t pc)
{
    static const uint16_t ops[8] = {
        0x2C1Du, 0xDC45u, 0x3486u, 0x5C4Au, 0x4846u, 0xDC44u, 0x34C6u, 0x51CFu};
    int val, rem, fit, n;
    uint32_t last_res = 0;
    int last_carry = 0;

    for (int i = 0; i < 8; i++) {
        if (md_read16(pc + (uint32_t)i * 2u) != ops[i])
            return 0;
    }
    if (md_read16(pc + 16u) != 0xFFF0u)
        return 0;
    val = (int)(cpu->d[7] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 0)
        return 0;
    fit = (rem + 11) / 80;
    if (fit <= 0)
        return 0;
    n = (val < fit) ? val : fit;
    for (int i = 0; i < n; i++) {
        uint32_t d6 = md_read32(cpu->a[5]);
        uint32_t w1;
        uint32_t w2;
        uint32_t sum;
        uint32_t a2 = cpu->a[2];

        cpu->a[5] += 4;
        sum = (d6 & 0xFFFFu) + (cpu->d[5] & 0xFFFFu);
        d6 = (d6 & 0xFFFF0000u) | (sum & 0xFFFFu);
        w1 = d6 & 0xFFFFu;
        md_write16(a2, (uint16_t)w1);
        a2 += 6;
        d6 = (d6 << 16) | (d6 >> 16);
        sum = (d6 & 0xFFFFu) + (cpu->d[4] & 0xFFFFu);
        d6 = (d6 & 0xFFFF0000u) | (sum & 0xFFFFu);
        w2 = d6 & 0xFFFFu;
        md_write16(a2, (uint16_t)w2);
        a2 += 2;
        cpu->a[2] = a2;
        cpu->d[6] = d6;
        last_res = w2;
        last_carry = (sum > 0xFFFFu);
    }
    cpu->d[7] = (cpu->d[7] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 80;
    cpu->pc = pc;
    set_logic_flags(cpu, last_res, 1);
    flag_set(cpu, FLAG_X, last_carry);
    return 1;
}

/* Fast-forward MOVE.W (An)+,Dm / ADD.W (abs.L),Dm / MOVE.W Dm,(Ak)+ /
 * DBRA loops (12 + 20 + 12 + 12 = 56 cycles per taken iteration). */
static M68K_NOINLINE int m68k_fast_add_stream_dbf(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    int areg = op & 7;
    int dm = (op >> 9) & 7;
    uint16_t op2 = md_read16(pc + 2);
    uint16_t op3 = md_read16(pc + 8);
    uint16_t dbf = md_read16(pc + 10);
    uint32_t src;
    int dreg, ak, val, rem, fit, n;
    uint32_t last_res = 0;
    int last_carry = 0;

    if (op2 != (uint16_t)(0xD079u | ((uint16_t)dm << 9)))
        return 0;
    if ((op3 & 0xF1F8u) != 0x30C0u)
        return 0;
    if ((int)(op3 & 7) != dm)
        return 0;
    if ((dbf & 0xFFF8u) != 0x51C8u)
        return 0;
    if (md_read16(pc + 12) != 0xFFF4u)
        return 0;
    dreg = dbf & 7;
    if (dreg == dm)
        return 0;
    val = (int)(cpu->d[dreg] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 44)
        return 0;
    fit = (rem + 11) / 56;
    if (fit <= 0)
        return 0;
    n = (val < fit) ? val : fit;
    src = md_read32(pc + 4) & 0xFFFFFFu;
    ak = (op3 >> 9) & 7;
    for (int i = 0; i < n; i++) {
        uint16_t word = md_read16(cpu->a[areg]);
        uint16_t addend = md_read16(src);
        uint32_t sum;
        uint32_t res;
        uint32_t dst;

        cpu->a[areg] += 2;
        sum = (uint32_t)word + addend;
        res = sum & 0xFFFFu;
        cpu->d[dm] = (cpu->d[dm] & 0xFFFF0000u) | res;
        dst = cpu->a[ak];
        cpu->a[ak] = dst + 2;
        md_write16(dst, (uint16_t)res);
        last_res = res;
        last_carry = (sum > 0xFFFFu);
    }
    cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 56;
    cpu->pc = pc;
    set_logic_flags(cpu, last_res, 1);
    flag_set(cpu, FLAG_X, last_carry);
    return 1;
}

/* Fast-forward MOVE.L #imm, d16(An) / DBRA loops (24 + 12 = 36 cycles). */
static M68K_NOINLINE int m68k_fast_movel_imm_disp_dbf(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    int an = (op >> 9) & 7;
    uint32_t imm = md_read32(pc + 2);
    int16_t disp = (int16_t)md_read16(pc + 6);
    uint16_t dbf = md_read16(pc + 8);
    uint32_t dst;
    int dreg, val, rem, fit, n;

    if ((dbf & 0xFFF8u) != 0x51C8u)
        return 0;
    if (md_read16(pc + 10) != 0xFFF6u)
        return 0;
    dreg = dbf & 7;
    val = (int)(cpu->d[dreg] & 0xFFFFu);
    if (val == 0)
        return 0;
    rem = max_cycles - cpu->cycles;
    if (rem <= 24)
        return 0;
    fit = (rem + 11) / 36;
    if (fit <= 0)
        return 0;
    n = (val < fit) ? val : fit;
    dst = cpu->a[an] + (uint32_t)(int32_t)disp;
    for (int i = 0; i < n; i++)
        md_write32(dst, imm);
    cpu->d[dreg] = (cpu->d[dreg] & 0xFFFF0000u) | (uint32_t)((val - n) & 0xFFFF);
    cpu->cycles += n * 36;
    cpu->pc = pc;
    set_logic_flags(cpu, imm, 2);
    return 1;
}

/* After one MOVE.B has been executed, run consecutive copies of the same
 * MOVE.B opcode (unrolled block copies/fills) until the opcode changes or
 * the slice budget is exhausted. Only postincrement-to-(A1)+ forms are
 * considered here. */
static M68K_NOINLINE void m68k_fast_move_byte_run(M68K *cpu, int max_cycles, uint16_t op)
{
    uint32_t pc = cpu->pc;
    uint8_t last = 0;
    int n = 0;

    (void)op;
    while (cpu->cycles < max_cycles) {
        uint16_t nx = md_read16(pc);
        int smode = (nx >> 3) & 7;
        int sreg = nx & 7;
        int dreg = (nx >> 9) & 7;
        int sstep, dstep, cost;
        uint8_t val;

        if ((nx & 0xFFC0u) != 0x12C0u)
            break;
        if ((smode != 0) && (smode != 3))
            break;
        sstep = (sreg == 7) ? 2 : 1;
        dstep = (dreg == 7) ? 2 : 1;
        cost = (smode == 3) ? 16 : 12;
        if (smode == 3) {
            uint32_t addr = cpu->a[sreg];

            val = md_read8(addr);
            cpu->a[sreg] = addr + (uint32_t)sstep;
        } else {
            val = (uint8_t)cpu->d[sreg];
        }
        {
            uint32_t daddr = cpu->a[dreg];

            cpu->a[dreg] = daddr + (uint32_t)dstep;
            md_write8(daddr, val);
        }
        last = val;
        pc += 2;
        cpu->cycles += cost;
        n++;
    }
    if (n > 0) {
        cpu->pc = pc;
        set_logic_flags(cpu, last, 0);
    }
}



/* Fast-forward the token-decode prefix of the MK3 decompressor:
 *   MOVE.B (A0)+,D0 / BPL / ... table dispatch through A4/A5/A6 or A3.
 * The instruction sequence is verified byte-for-byte before use. */
static M68K_NOINLINE int m68k_fast_decomp_decode(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    static const uint16_t sig[35] = {
        0x1018u, 0x6A16u, 0xD040u, 0x7200u, 0x1200u, 0xE749u, 0x1218u, 0x5241u,
        0x2449u, 0x94C1u, 0xC042u, 0x4EF4u, 0x0000u, 0x0800u, 0x0006u, 0x6708u,
        0xC044u, 0xD040u, 0x4EF5u, 0x0000u, 0x0800u, 0x0005u, 0x660Eu, 0xC043u,
        0x6700u, 0x0A02u, 0x1218u, 0xD040u, 0x4EF6u, 0x0000u, 0xC043u, 0x4440u,
        0x12F1u, 0x00FFu, 0x4ED3u};
    static uint32_t cached_pc;
    static const uint8_t *cached_rom;
    uint32_t d0, d1, a0, a1, a2;
    uint8_t b;
    int cyc;

    if (op != 0x1018u)
        return 0;
    if ((cached_pc != pc) || (cached_rom != g_md.rom)) {
        for (int i = 0; i < 35; i++) {
            if (md_read16(pc + (uint32_t)i * 2u) != sig[i])
                return 0;
        }
        cached_pc = pc;
        cached_rom = g_md.rom;
    }
    if ((max_cycles - cpu->cycles) < 108)
        return 0;

    d0 = cpu->d[0];
    d1 = cpu->d[1];
    a0 = cpu->a[0];
    a1 = cpu->a[1];
    a2 = cpu->a[2];

    /* MOVE.B (A0)+,D0 */
    b = md_read8(a0++);
    d0 = (d0 & 0xFFFFFF00u) | (uint32_t)b;
    set_logic_flags(cpu, b, 0);
    cyc = 12;
    /* BPL */
    cyc += 8;
    if (flag_get(cpu, FLAG_N)) {
        /* bit7 set */
        uint32_t res;

        /* ADD.W D0,D0 */
        res = add_flags(cpu, d0 & 0xFFFFu, d0 & 0xFFFFu, 0, 1, 0);
        d0 = (d0 & 0xFFFF0000u) | res;
        cyc += 8;
        /* MOVEQ #0,D1; MOVE.B D0,D1; LSL.W #3,D1; MOVE.B (A0)+,D1; ADDQ.W #1,D1 */
        d1 = 0;
        set_logic_flags(cpu, 0, 2);
        cyc += 8;
        b = (uint8_t)d0;
        d1 = (uint32_t)b;
        set_logic_flags(cpu, b, 0);
        cyc += 8;
        res = do_shift(cpu, 1, 1, 3, 1, d1 & 0xFFFFu);
        d1 = (d1 & 0xFFFF0000u) | res;
        cyc += 8;
        b = md_read8(a0++);
        d1 = (d1 & 0xFFFFFF00u) | (uint32_t)b;
        set_logic_flags(cpu, b, 0);
        cyc += 12;
        res = add_flags(cpu, d1 & 0xFFFFu, 1u, 0, 1, 0);
        d1 = (d1 & 0xFFFF0000u) | res;
        cyc += 8;
        /* MOVEA.L A1,A2; SUBA.W D1,A2 */
        a2 = a1;
        cyc += 8;
        a2 -= (uint32_t)(int32_t)(int16_t)(d1 & 0xFFFFu);
        cyc += 8;
        /* AND.W D2,D0 */
        res = (d0 & 0xFFFFu) & (cpu->d[2] & 0xFFFFu);
        d0 = (d0 & 0xFFFF0000u) | res;
        set_logic_flags(cpu, res, 1);
        cyc += 8;
        /* JMP (A4,D0.W) */
        cyc += 12;
        cpu->d[0] = d0;
        cpu->d[1] = d1;
        cpu->a[0] = a0;
        cpu->a[1] = a1;
        cpu->a[2] = a2;
        cpu->cycles += cyc;
        cpu->pc = cpu->a[4] + (uint32_t)(int32_t)(int16_t)(d0 & 0xFFFFu);
        return 1;
    }

    /* BPL taken: BCA4 BTST #6,D0 */
    cyc += 12;
    flag_set(cpu, FLAG_Z, (d0 & 0x0040u) == 0u);
    /* BEQ.B -> BCA8 */
    cyc += 8;
    if (!flag_get(cpu, FLAG_Z)) {
        /* bit6 set */
        uint32_t res;

        /* AND.W D4,D0 */
        res = (d0 & 0xFFFFu) & (cpu->d[4] & 0xFFFFu);
        d0 = (d0 & 0xFFFF0000u) | res;
        set_logic_flags(cpu, res, 1);
        cyc += 8;
        /* ADD.W D0,D0 */
        res = add_flags(cpu, d0 & 0xFFFFu, d0 & 0xFFFFu, 0, 1, 0);
        d0 = (d0 & 0xFFFF0000u) | res;
        cyc += 8;
        /* JMP (A5,D0.W) */
        cyc += 12;
        cpu->d[0] = d0;
        cpu->d[1] = d1;
        cpu->a[0] = a0;
        cpu->a[1] = a1;
        cpu->a[2] = a2;
        cpu->cycles += cyc;
        cpu->pc = cpu->a[5] + (uint32_t)(int32_t)(int16_t)(d0 & 0xFFFFu);
        return 1;
    }

    /* BCA4 BTST #5,D0 */
    cyc += 12;
    flag_set(cpu, FLAG_Z, (d0 & 0x0020u) == 0u);
    /* BNE.B -> BCC6 */
    cyc += 8;
    if (flag_get(cpu, FLAG_Z)) {
        uint32_t res;

        /* AND.W D3,D0 */
        res = (d0 & 0xFFFFu) & (cpu->d[3] & 0xFFFFu);
        d0 = (d0 & 0xFFFF0000u) | res;
        set_logic_flags(cpu, res, 1);
        cyc += 8;
        /* BEQ.W -> C6BE */
        cyc += 12;
        if (flag_get(cpu, FLAG_Z)) {
            cpu->d[0] = d0;
            cpu->d[1] = d1;
            cpu->a[0] = a0;
            cpu->a[1] = a1;
            cpu->a[2] = a2;
            cpu->cycles += cyc;
            cpu->pc = 0xC6BEu;
            return 1;
        }
        /* MOVE.B (A0)+,D1 */
        b = md_read8(a0++);
        d1 = (d1 & 0xFFFFFF00u) | (uint32_t)b;
        set_logic_flags(cpu, b, 0);
        cyc += 12;
        /* ADD.W D0,D0 */
        res = add_flags(cpu, d0 & 0xFFFFu, d0 & 0xFFFFu, 0, 1, 0);
        d0 = (d0 & 0xFFFF0000u) | res;
        cyc += 8;
        /* JMP (A6,D0.W) */
        cyc += 12;
        cpu->d[0] = d0;
        cpu->d[1] = d1;
        cpu->a[0] = a0;
        cpu->a[1] = a1;
        cpu->a[2] = a2;
        cpu->cycles += cyc;
        cpu->pc = cpu->a[6] + (uint32_t)(int32_t)(int16_t)(d0 & 0xFFFFu);
        return 1;
    }

    /* bit5 set: AND.W D3,D0; NEG.W D0; MOVE.B -1(A1,D0.W),(A1)+; JMP (A3) */
    {
        uint32_t res;

        res = (d0 & 0xFFFFu) & (cpu->d[3] & 0xFFFFu);
        d0 = (d0 & 0xFFFF0000u) | res;
        set_logic_flags(cpu, res, 1);
        cyc += 8;
        res = sub_flags(cpu, 0, d0 & 0xFFFFu, 0, 1, 0);
        d0 = (d0 & 0xFFFF0000u) | res;
        cyc += 8;
        {
            uint32_t saddr = a1 + (uint32_t)((int32_t)(int16_t)(d0 & 0xFFFFu) - 1);
            uint8_t v = md_read8(saddr);

            md_write8(a1, v);
            a1 += 1u;
            set_logic_flags(cpu, v, 0);
        }
        cyc += 20;
        cyc += 8;
        cpu->d[0] = d0;
        cpu->d[1] = d1;
        cpu->a[0] = a0;
        cpu->a[1] = a1;
        cpu->a[2] = a2;
        cpu->cycles += cyc;
        cpu->pc = cpu->a[3];
        return 1;
    }
}


/* Fast-forward MK3's controller/multitap probe routine at 0xCE10. The
 * routine is straight-line 68k I/O code around the controller ports and
 * the Z80 bus request register; emulate it directly when the current PC
 * matches the verified code sequence. */
static M68K_NOINLINE int m68k_fast_controller_read(M68K *cpu, int max_cycles, uint32_t pc)
{
    static const uint16_t sig[145] = {
        0x48E7u, 0x7C80u, 0x33FCu, 0x0100u, 0x00A1u, 0x1100u, 0x33FCu, 0x0100u, 0x00A1u, 0x1200u, 0x0839u, 0x0000u,
        0x00A1u, 0x1100u, 0x66F6u, 0x7000u, 0x0C41u, 0x0002u, 0x6200u, 0x00EEu, 0xD241u, 0x207Cu, 0x00A1u, 0x0003u,
        0x11BCu, 0x0040u, 0x1006u, 0x4E71u, 0x4E71u, 0x11BCu, 0x0040u, 0x1000u, 0x7400u, 0x4E71u, 0x4E71u, 0x4E71u,
        0x1430u, 0x1000u, 0x0C02u, 0x0070u, 0x6700u, 0x00C2u, 0x11BCu, 0x0000u, 0x1000u, 0xE14Au, 0x1430u, 0x1000u,
        0x0C02u, 0x003Fu, 0x6700u, 0x00AEu, 0x11BCu, 0x0040u, 0x1000u, 0x7600u, 0x4E71u, 0x4E71u, 0x4E71u, 0x1630u,
        0x1000u, 0x11BCu, 0x0000u, 0x1000u, 0xE14Bu, 0x1630u, 0x1000u, 0x11BCu, 0x0040u, 0x1000u, 0x7800u, 0x4E71u,
        0x4E71u, 0x4E71u, 0x1830u, 0x1000u, 0x11BCu, 0x0000u, 0x1000u, 0xE14Cu, 0x1830u, 0x1000u, 0x11BCu, 0x0040u,
        0x1000u, 0x7A00u, 0x4E71u, 0x4E71u, 0x4E71u, 0x1A30u, 0x1000u, 0x11BCu, 0x0000u, 0x1000u, 0xE14Du, 0x1A30u,
        0x1000u, 0x11BCu, 0x0040u, 0x1000u, 0xB642u, 0x6600u, 0x0048u, 0xB843u, 0x6700u, 0x002Cu, 0x0244u, 0x000Fu,
        0x6600u, 0x003Au, 0x1002u, 0xE948u, 0xE04Au, 0x1002u, 0xE508u, 0xE448u, 0x0280u, 0x0000u, 0x00FFu, 0xE90Du,
        0xE94Du, 0x8045u, 0x0080u, 0x8000u, 0x0000u, 0x6000u, 0x0018u, 0x1002u, 0xE948u, 0xE04Au, 0x1002u, 0xE508u,
        0xE448u, 0x0280u, 0x0000u, 0x00FFu, 0x0040u, 0xFF00u, 0x33FCu, 0x0000u, 0x00A1u, 0x1100u, 0x4CDFu, 0x013Eu,
        0x4E75u};
    static uint32_t cached_pc;
    static const uint8_t *cached_rom;
    uint32_t d1w, d2, d3, d4, d5, addr, data_addr, ctrl_addr;
    uint32_t d0 = 0;
    int cyc = 0;
    uint32_t sp;

    if ((cached_pc != pc) || (cached_rom != g_md.rom)) {
        for (int i = 0; i < 145; i++) {
            if (md_read16(pc + (uint32_t)i * 2u) != sig[i])
                return 0;
        }
        cached_pc = pc;
        cached_rom = g_md.rom;
    }
    if ((max_cycles - cpu->cycles) < 924)
        return 0;

    sp = cpu->a[7];
    /* MOVEM.L D1-D5/A0,-(A7): preserve stack memory side effects. */
    md_write32(sp - 4u, cpu->a[0]);
    md_write32(sp - 8u, cpu->d[5]);
    md_write32(sp - 12u, cpu->d[4]);
    md_write32(sp - 16u, cpu->d[3]);
    md_write32(sp - 20u, cpu->d[2]);
    md_write32(sp - 24u, cpu->d[1]);
    cyc += 12;
    md_write16(0x00A11100u, 0x0100u);
    cyc += 24;
    md_write16(0x00A11200u, 0x0100u);
    cyc += 24;
    for (;;) {
        uint8_t v = md_read8(0x00A11100u);

        cyc += 24 + 8;
        if (!(v & 1u))
            break;
    }
    d0 = 0;
    cyc += 8;
    d1w = (uint16_t)(cpu->d[1] & 0xFFFFu);
    cyc += 12;
    cyc += 12;
    if (d1w > 2u) {
        md_write16(0x00A11100u, 0);
        cyc += 24 + 12 + 8;
        set_logic_flags(cpu, 0, 1);
        cpu->d[0] = d0;
        cpu->a[7] = sp + 4u;
        cpu->pc = md_read32(sp);
        cpu->cycles += cyc;
        return 1;
    }
    {
        uint16_t d1s = (uint16_t)(d1w + d1w);

        data_addr = 0x00A10003u + (uint32_t)(int32_t)(int16_t)d1s;
        ctrl_addr = data_addr + 6u;
    }
    cyc += 8 + 16;

    /* channel 0 control/data */
    md_write8(ctrl_addr, 0x40);
    cyc += 20;
    cyc += 8 + 8;
    md_write8(data_addr, 0x40);
    cyc += 20;
    d2 = 0;
    cyc += 8 + 8 + 8 + 8;
    d2 = (d2 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    cyc += 12;
    cyc += 12;
    if ((d2 & 0xFFu) == 0x70u)
        goto exit_cf24;
    md_write8(data_addr, 0);
    cyc += 20;
    {
        uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 8, 1, d2 & 0xFFFFu);

        d2 = (d2 & 0xFFFF0000u) | res;
    }
    cyc += 8;
    d2 = (d2 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    cyc += 12;
    cyc += 12;
    if ((d2 & 0xFFu) == 0x3Fu)
        goto exit_cf24;
    md_write8(data_addr, 0x40);
    cyc += 20;

    d3 = 0;
    cyc += 8;
    cyc += 8 + 8 + 8;
    d3 = (d3 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    md_write8(data_addr, 0);
    cyc += 20;
    {
        uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 8, 1, d3 & 0xFFFFu);

        d3 = (d3 & 0xFFFF0000u) | res;
    }
    cyc += 8;
    d3 = (d3 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    md_write8(data_addr, 0x40);
    cyc += 20;

    d4 = 0;
    cyc += 8;
    cyc += 8 + 8 + 8;
    d4 = (d4 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    md_write8(data_addr, 0);
    cyc += 20;
    {
        uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 8, 1, d4 & 0xFFFFu);

        d4 = (d4 & 0xFFFF0000u) | res;
    }
    cyc += 8;
    d4 = (d4 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    md_write8(data_addr, 0x40);
    cyc += 20;

    d5 = 0;
    cyc += 8;
    cyc += 8 + 8 + 8;
    d5 = (d5 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    md_write8(data_addr, 0);
    cyc += 20;
    {
        uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 8, 1, d5 & 0xFFFFu);

        d5 = (d5 & 0xFFFF0000u) | res;
    }
    cyc += 8;
    d5 = (d5 & 0xFFFFFF00u) | md_read8(data_addr);
    cyc += 16;
    md_write8(data_addr, 0x40);
    cyc += 20;

    cyc += 8;
    cyc += 12;
    if ((d3 & 0xFFFFu) != (d2 & 0xFFFFu))
        goto exit_cf24;
    cyc += 8;
    cyc += 12;
    if ((d4 & 0xFFFFu) != (d3 & 0xFFFFu)) {
        uint16_t v = (uint16_t)(d4 & 0x000Fu);

        d4 = (d4 & 0xFFFF0000u) | v;
        cyc += 12;
        cyc += 12;
        if (v != 0u)
            goto exit_cf24;

        /* CEEC path */
        d0 = (d0 & 0xFFFFFF00u) | (d2 & 0xFFu);
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 4, 1, d0 & 0xFFFFu);

            d0 = (d0 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 0, 8, 1, d2 & 0xFFFFu);

            d2 = (d2 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        d0 = (d0 & 0xFFFFFF00u) | (d2 & 0xFFu);
        cyc += 8;
        {
            uint8_t res = (uint8_t)do_shift(cpu, 1, 1, 2, 0, d0 & 0xFFu);

            d0 = (d0 & 0xFFFFFF00u) | res;
        }
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 0, 2, 1, d0 & 0xFFFFu);

            d0 = (d0 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        d0 &= 0x000000FFu;
        cyc += 16;
        {
            uint8_t res = (uint8_t)do_shift(cpu, 1, 1, 4, 0, d5 & 0xFFu);

            d5 = (d5 & 0xFFFFFF00u) | res;
        }
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 4, 1, d5 & 0xFFFFu);

            d5 = (d5 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        d0 = (d0 & 0xFFFF0000u) | ((d0 & 0xFFFFu) | (d5 & 0xFFFFu));
        cyc += 8;
        d0 |= 0x80000000u;
        cyc += 16;
        cyc += 12;
    } else {
        /* CF0E path */
        d0 = (d0 & 0xFFFFFF00u) | (d2 & 0xFFu);
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 1, 4, 1, d0 & 0xFFFFu);

            d0 = (d0 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 0, 8, 1, d2 & 0xFFFFu);

            d2 = (d2 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        d0 = (d0 & 0xFFFFFF00u) | (d2 & 0xFFu);
        cyc += 8;
        {
            uint8_t res = (uint8_t)do_shift(cpu, 1, 1, 2, 0, d0 & 0xFFu);

            d0 = (d0 & 0xFFFFFF00u) | res;
        }
        cyc += 8;
        {
            uint16_t res = (uint16_t)do_shift(cpu, 1, 0, 2, 1, d0 & 0xFFFFu);

            d0 = (d0 & 0xFFFF0000u) | res;
        }
        cyc += 8;
        d0 &= 0x000000FFu;
        cyc += 16;
        d0 = (d0 & 0xFFFF0000u) | ((d0 & 0xFFFFu) | 0xFF00u);
        cyc += 12;
    }

exit_cf24:
    md_write16(0x00A11100u, 0);
    set_logic_flags(cpu, 0, 1);
    cpu->d[0] = d0;
    cpu->a[7] = sp + 4u;
    cpu->pc = md_read32(sp);
    cpu->cycles += cyc + 24 + 12 + 8;
    return 1;
}

/* Fast-forward the MK3 sprite-script list builder loop. The hot loop walks
 * packed script bytes, updates two output streams (A5 words and A2 records),
 * and runs ~60 68k instructions per emitted record. The code sequence is
 * matched against a signature before use, so this is safe for other code. */
static M68K_NOINLINE int m68k_fast_sprite_script_loop(M68K *cpu, int max_cycles, uint32_t pc, uint16_t op)
{
    static const uint16_t sig[135] = {
        0x0C39u, 0x0050u, 0x00FFu, 0x9F49u, 0x6400u, 0x01B2u, 0x4A03u, 0x6614u, 0x161Cu, 0x6700u, 0x01A8u, 0x1003u,
        0x0200u, 0x000Fu, 0x13C0u, 0x00FFu, 0x9F4Au, 0xE80Bu, 0x5303u, 0x7A00u, 0x1A39u, 0x00FFu, 0x9F4Au, 0x2C79u,
        0x00FFu, 0x9EACu, 0x5256u, 0x7000u, 0x101Cu, 0x3200u, 0xE808u, 0x6710u, 0x2C6Bu, 0x001Eu, 0x1036u, 0x0000u,
        0xD039u, 0x00FFu, 0x9F44u, 0x6002u, 0x101Cu, 0x13C0u, 0x00FFu, 0x9F44u, 0x4880u, 0x0241u, 0x000Fu, 0x6710u,
        0x2C6Bu, 0x0022u, 0x1236u, 0x1000u, 0xD239u, 0x00FFu, 0x9F45u, 0x6002u, 0x121Cu, 0x13C1u, 0x00FFu, 0x9F45u,
        0x4881u, 0x3E28u, 0x001Eu, 0x0807u, 0x0003u, 0x670Eu, 0x4440u, 0x3E05u, 0xDE47u, 0x4DFAu, 0xFE2Eu, 0x9076u,
        0x7000u, 0x0640u, 0x0080u, 0x3AC0u, 0x3E28u, 0x001Eu, 0x0807u, 0x0004u, 0x670Eu, 0x4441u, 0x3E05u, 0xDE47u,
        0x4DFAu, 0xFE30u, 0x9276u, 0x7000u, 0x0641u, 0x0080u, 0x3AC1u, 0x5479u, 0x00FFu, 0x9EF6u, 0x5239u, 0x00FFu,
        0x9F49u, 0x1579u, 0x00FFu, 0x9F49u, 0x0003u, 0x1545u, 0x0002u, 0x3028u, 0x001Eu, 0x0200u, 0x0018u, 0x8068u,
        0x0022u, 0x1F00u, 0x301Fu, 0x4200u, 0xD042u, 0xD079u, 0x00FFu, 0x9EE8u, 0x3540u, 0x0004u, 0x504Au, 0x7000u,
        0x4DFAu, 0xFDB8u, 0x1036u, 0x5000u, 0x4A28u, 0x004Au, 0x6E38u, 0xD440u, 0x5340u, 0x3228u, 0x001Eu, 0x0801u,
        0x000Cu, 0x6600u, 0xFEF4u};

    uint32_t a0, a2, a3, a4, a5, a6;
    uint32_t d0, d1, d2, d3, d5, d7;
    int remaining, done = 0;

    static uint32_t cached_pc;
    static const uint8_t *cached_rom;

    if (op != 0x0C39u)
        return 0;
    if ((md_read16(pc + 8u) != 0x6400u) || (md_read16(pc + 12u) != 0x4A03u))
        return 0;
    if (md_read8(0xFF9F49u) >= 0x50u)
        return 0;
    if ((cached_pc != pc) || (cached_rom != g_md.rom)) {
        for (int i = 0; i < 135; i++) {
            if (md_read16(pc + (uint32_t)i * 2u) != sig[i])
                return 0;
        }
        cached_pc = pc;
        cached_rom = g_md.rom;
    }

    a0 = cpu->a[0];
    a2 = cpu->a[2];
    a3 = cpu->a[3];
    a4 = cpu->a[4];
    a5 = cpu->a[5];
    a6 = cpu->a[6];
    d0 = cpu->d[0];
    d1 = cpu->d[1];
    d2 = cpu->d[2];
    d3 = cpu->d[3];
    d5 = cpu->d[5];
    d7 = cpu->d[7];
    remaining = max_cycles - cpu->cycles;

    while (remaining >= 1000) {
        uint8_t count = md_read8(0xFF9F49u);
        uint16_t page = md_read16(a0 + 0x1Eu);
        uint32_t d3low = d3 & 0xFFu;
        int cyc;
        uint16_t xw, yw, w1ef;
        uint8_t xb, yb;
        uint32_t sp;

        if (count >= 0x50u)
            break;
        if ((page & 0x1000u) == 0u)
            break;
        if ((int8_t)md_read8(a0 + 0x4Au) > 0)
            break;
        if ((d3low == 0u) && (md_read8(a4) == 0u))
            break;

        cyc = 52; /* CMPI.B, BCC.W, TST.B, BNE.B */
        if (d3low == 0u) {
            uint8_t cb = md_read8(a4++);
            uint8_t nib = cb & 0x0Fu;

            cyc += 12 + 12 + 8 + 12 + 20 + 8; /* 9DAC..9DBE */
            md_write8(0xFF9F4Au, nib);
            d3 = (d3 & 0xFFFFFF00u) | (uint32_t)(cb >> 4);
        }
        /* 9DC0 SUBQ.B #1,D3 */
        d3 = (d3 & 0xFFFFFF00u) | (uint32_t)((d3 - 1u) & 0xFFu);
        cyc += 8;
        /* 9DC2 MOVEQ #0,D5; 9DC4 MOVE.B $FF9F4A.L,D5 */
        d5 = md_read8(0xFF9F4Au);
        cyc += 8 + 20;
        /* 9DCA MOVEA.L $FF9EAC.L,A6; 9DD0 ADDQ.W #1,(A6) */
        a6 = md_read32(0xFF9EACu);
        md_write16(a6, (uint16_t)(md_read16(a6) + 1u));
        cyc += 20 + 16;
        /* 9DD2 MOVEQ #0,D0; 9DD4 MOVE.B (A4)+,D0; 9DD6 MOVE.W D0,D1 */
        d0 = 0;
        {
            uint8_t b1 = md_read8(a4++);
            uint8_t hib = b1 >> 4;

            d0 = b1;
            d1 = (d1 & 0xFFFF0000u) | (uint32_t)b1;
            cyc += 8 + 12 + 8;
            /* 9DD8 LSR.B #4,D0; 9DDA BEQ.B 9DEC */
            cyc += 8 + 8;
            if (hib == 0u) {
                d0 = md_read8(a4++);
                cyc += 12;
            } else {
                a6 = md_read32(a3 + 0x1Eu);
                d0 = (uint8_t)(md_read8(a6 + (uint32_t)hib) + md_read8(0xFF9F44u));
                cyc += 16 + 16 + 20 + 8;
            }
        }
        xb = (uint8_t)d0;
        /* 9DEE MOVE.B D0,$FF9F44.L; 9DF4 EXT.W D0 */
        md_write8(0xFF9F44u, xb);
        xw = (uint16_t)(int16_t)(int8_t)xb;
        d0 = (d0 & 0xFFFF0000u) | (uint32_t)xw;
        cyc += 20 + 8;
        /* 9DF6 ANDI.W #$F,D1; 9DFA BEQ.B 9E0C */
        {
            uint16_t nib = (uint16_t)((d1 & 0xFFFFu) & 0x000Fu);

            d1 = (d1 & 0xFFFF0000u) | (uint32_t)nib;
            cyc += 12 + 8;
            if (nib == 0u) {
                d1 = (d1 & 0xFFFFFF00u) | (uint32_t)md_read8(a4++);
                cyc += 12;
            } else {
                uint8_t v;

                a6 = md_read32(a3 + 0x22u);
                v = (uint8_t)(md_read8(a6 + (uint32_t)nib) + md_read8(0xFF9F45u));
                d1 = (d1 & 0xFFFFFF00u) | (uint32_t)v;
                cyc += 16 + 16 + 20 + 8;
            }
        }
        yb = (uint8_t)d1;
        /* 9E0E MOVE.B D1,$FF9F45.L; 9E14 EXT.W D1 */
        md_write8(0xFF9F45u, yb);
        yw = (uint16_t)(int16_t)(int8_t)yb;
        d1 = (d1 & 0xFFFF0000u) | (uint32_t)yw;
        cyc += 20 + 8;
        /* 9E16 MOVE.W $1E(A0),D7; 9E1A BTST #3,D7; 9E1E BEQ.B 9E2E */
        d7 = (d7 & 0xFFFF0000u) | (uint32_t)page;
        cyc += 16 + 12 + 8;
        if (page & 0x0008u) {
            uint16_t dw;

            xw = (uint16_t)(-(int16_t)xw);
            d7 = (d7 & 0xFFFF0000u) | (uint32_t)(d5 & 0xFFFFu);
            dw = (uint16_t)((d7 & 0xFFFFu) << 1);
            d7 = (d7 & 0xFFFF0000u) | (uint32_t)dw;
            a6 = 0x9C56u;
            xw = (uint16_t)(xw - md_read16(0x9C56u + (uint32_t)dw));
            cyc += 8 + 8 + 8 + 12 + 16;
        }
        /* 9E2E ADDI.W #$80,D0; 9E32 MOVE.W D0,(A5)+ */
        xw = (uint16_t)(xw + 0x0080u);
        d0 = (d0 & 0xFFFF0000u) | (uint32_t)xw;
        md_write16(a5, xw);
        a5 += 2;
        cyc += 12 + 12;
        /* 9E34 MOVE.W $1E(A0),D7; 9E38 BTST #4,D7; 9E3C BEQ.B 9E4C */
        d7 = (d7 & 0xFFFF0000u) | (uint32_t)page;
        cyc += 16 + 12 + 8;
        if (page & 0x0010u) {
            uint16_t dw;

            yw = (uint16_t)(-(int16_t)yw);
            d7 = (d7 & 0xFFFF0000u) | (uint32_t)(d5 & 0xFFFFu);
            dw = (uint16_t)((d7 & 0xFFFFu) << 1);
            d7 = (d7 & 0xFFFF0000u) | (uint32_t)dw;
            a6 = 0x9C76u;
            yw = (uint16_t)(yw - md_read16(0x9C76u + (uint32_t)dw));
            cyc += 8 + 8 + 8 + 12 + 16;
        }
        /* 9E4C ADDI.W #$80,D1; 9E50 MOVE.W D1,(A5)+ */
        yw = (uint16_t)(yw + 0x0080u);
        d1 = (d1 & 0xFFFF0000u) | (uint32_t)yw;
        md_write16(a5, yw);
        a5 += 2;
        cyc += 12 + 12;
        /* 9E52 ADDQ.W #2,$FF9EF6.L; 9E58 ADDQ.B #1,$FF9F49.L */
        md_write16(0xFF9EF6u, (uint16_t)(md_read16(0xFF9EF6u) + 2u));
        {
            uint8_t cnt2 = (uint8_t)(md_read8(0xFF9F49u) + 1u);

            md_write8(0xFF9F49u, cnt2);
            /* 9E5E MOVE.B $FF9F49.L,$3(A2); 9E66 MOVE.B D5,$2(A2) */
            md_write8(a2 + 3u, cnt2);
            md_write8(a2 + 2u, (uint8_t)d5);
            cyc += 24 + 24 + 28 + 16;
        }
        /* 9E6A MOVE.W $1E(A0),D0; 9E6E ANDI.B #$18,D0; 9E72 OR.W $22(A0),D0 */
        {
            uint16_t w22 = md_read16(a0 + 0x22u);
            uint8_t stackbyte;
            uint16_t popped;

            d0 = (d0 & 0xFFFF0000u) | (uint32_t)page;
            d0 = (d0 & 0xFFFFFF00u) | (d0 & 0x0018u);
            d0 = (d0 & 0xFFFF0000u) | ((d0 & 0xFFFFu) | w22);
            cyc += 16 + 12 + 16;
            /* 9E76 MOVE.B D0,-(A7); 9E78 MOVE.W (A7)+,D0 */
            stackbyte = (uint8_t)d0;
            sp = cpu->a[7];
            md_write8(sp - 2u, stackbyte);
            popped = (uint16_t)(((uint16_t)stackbyte << 8) | md_read8(sp - 1u));
            d0 = (d0 & 0xFFFF0000u) | (uint32_t)popped;
            cyc += 12 + 12;
            /* 9E7A CLR.B D0; 9E7C ADD.W D2,D0; 9E7E ADD.W $FF9EE8.L,D0 */
            d0 &= 0xFFFFFF00u;
            d0 = (d0 & 0xFFFF0000u) | (uint32_t)((uint16_t)((d0 & 0xFFFFu) + (d2 & 0xFFFFu)));
            d0 = (d0 & 0xFFFF0000u) | (uint32_t)((uint16_t)((d0 & 0xFFFFu) + md_read16(0xFF9EE8u)));
            cyc += 8 + 8 + 20;
            /* 9E84 MOVE.W D0,$4(A2) */
            md_write16(a2 + 4u, (uint16_t)d0);
            cyc += 16;
        }
        /* 9E88 ADDQ.W #8,A2; 9E8A MOVEQ #0,D0; 9E8C LEA $9C46(PC),A6;
         * 9E90 MOVE.B (A6,D5.W),D0; 9E94 TST.B $4A(A0); 9E98 BGT.B */
        a2 += 8;
        {
            uint8_t tbl = md_read8(0x9C46u + (uint32_t)(d5 & 0xFFFFu));

            a6 = 0x9C46u;
            d0 = (uint32_t)tbl;
            cyc += 8 + 8 + 12 + 16 + 16 + 8;
            /* 9E9A ADD.W D0,D2; 9E9C SUBQ.W #1,D0 */
            d2 = (d2 & 0xFFFF0000u) | (uint32_t)((uint16_t)((d2 & 0xFFFFu) + (uint16_t)d0));
            sub_flags(cpu, (uint32_t)(uint16_t)d0, 1u, 0, 1, 0);
            d0 = (d0 - 1u) & 0xFFFFu;
            cyc += 8 + 8;
        }
        /* 9E9E MOVE.W $1E(A0),D1; 9EA2 BTST #$C,D1; 9EA6 BNE.W 9D9C */
        w1ef = md_read16(a0 + 0x1Eu);
        d1 = (d1 & 0xFFFF0000u) | (uint32_t)w1ef;
        set_logic_flags(cpu, (uint32_t)w1ef, 1);
        flag_set(cpu, FLAG_Z, ((w1ef & 0x1000u) == 0u));
        cyc += 16 + 12 + 12;

        cpu->cycles += cyc;
        remaining -= cyc;
        done = 1;
        if ((w1ef & 0x1000u) == 0u) {
            /* Branch not taken: leave PC at 9EAA for the parser path. */
            cpu->a[0] = a0;
            cpu->a[2] = a2;
            cpu->a[3] = a3;
            cpu->a[4] = a4;
            cpu->a[5] = a5;
            cpu->a[6] = a6;
            cpu->d[0] = d0;
            cpu->d[1] = d1;
            cpu->d[2] = d2;
            cpu->d[3] = d3;
            cpu->d[5] = d5;
            cpu->d[7] = d7;
            cpu->pc = pc + 0x010Eu;
            return 1;
        }
    }

    if (!done)
        return 0;

    cpu->a[0] = a0;
    cpu->a[2] = a2;
    cpu->a[3] = a3;
    cpu->a[4] = a4;
    cpu->a[5] = a5;
    cpu->a[6] = a6;
    cpu->d[0] = d0;
    cpu->d[1] = d1;
    cpu->d[2] = d2;
    cpu->d[3] = d3;
    cpu->d[5] = d5;
    cpu->d[7] = d7;
    cpu->pc = pc;
    return 1;
}

void m68k_run(int max_cycles)
{
    M68K *cpu = &g_md.cpu;
    cpu->cycles = 0;

    if (cpu->halted)
        return;
    if (cpu->stopped && !(cpu->pending_irq > ((cpu->sr >> 8) & 7))) {
        cpu->cycles = max_cycles;
        return;
    }
    {
        const uint8_t *rom = g_md.rom;
        const uint32_t rom_mask = g_md.rom_mask;
        const int plain_rom = (rom != NULL) && (rom_mask != 0) && !g_md.mapper_ssf2 && !g_md.rom_no_mirror;
        uint8_t *ram = g_md.ram;
        int pending_irq = cpu->pending_irq;

        while (cpu->cycles < max_cycles) {
            if (pending_irq && (pending_irq > ((cpu->sr >> 8) & 7))) {
                int level = pending_irq;
                uint32_t old_sr = cpu->sr;

                cpu->pending_irq = 0;
                pending_irq = 0;
                cpu->stopped = 0;
                if ((cpu->sr & SR_S) == 0)
                    m68k_swap_stacks(cpu);
                cpu->sr = (cpu->sr & ~0x0700u) | ((uint32_t)level << 8) | SR_S;
                cpu->sr &= ~SR_T;
                push32(cpu, cpu->pc);
                push16(cpu, (uint16_t)old_sr);
                cpu->pc = md_read32((uint32_t)(24 + level) * 4);
                cpu->cycles += 40;
                continue;
            }
            if (cpu->stopped) {
                cpu->cycles = max_cycles;
                break;
            }
            {
                uint32_t op_pc = cpu->pc;
                uint32_t faddr = op_pc & 0xFFFFFFu;
                uint32_t line;
                uint16_t op;

                if (plain_rom && (faddr < 0x400000u)) {
                    uint32_t i = faddr & rom_mask;

                    op = (uint16_t)(((uint16_t)rom[i] << 8) | rom[(i + 1) & rom_mask]);
                } else if (faddr < 0x400000u) {
                    if (g_md.mapper_ssf2 || !rom_mask) {
                        const uint8_t *p = g_md.rom_seg_ptr[(faddr >> 16) & 0x3F];
                        uint32_t off = faddr & 0xFFFF;

                        if ((p != NULL) && (off <= 0xFFFEu))
                            op = (uint16_t)(((uint16_t)p[off] << 8) | p[off + 1]);
                        else
                            op = md_read16(op_pc);
                    } else if (rom && rom_mask) {
                        if (cpu_rom_open_bus(faddr)) {
                            op = 0xFFFFu;
                        } else {
                            uint32_t i = faddr & rom_mask;

                            if (cpu_rom_open_bus(faddr + 1))
                                op = (uint16_t)(((uint16_t)rom[i] << 8) | 0xFFu);
                            else
                                op = (uint16_t)(((uint16_t)rom[i] << 8) | rom[(i + 1) & rom_mask]);
                        }
                    } else {
                        op = md_read16(op_pc);
                    }
                } else if (faddr >= 0xE00000u) {
                    uint32_t i = faddr & 0xFFFFu;

                    op = (uint16_t)(((uint16_t)ram[i] << 8) | ram[(i + 1) & 0xFFFFu]);
                } else {
                    op = md_read16(op_pc);
                }

                line = (op >> 12) & 0xF;
                switch (line) {
                    case 0x1:
                        if ((op == 0x1018u) && m68k_fast_decomp_decode(cpu, max_cycles, op_pc, op))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        goto do_move;
                    case 0x2:
                        if (((op & 0xF1FFu) == 0x2038u) && m68k_fast_move_wait_loop(cpu, max_cycles, op_pc, op))
                            continue;
                        if (((op & 0xF1FFu) == 0x217Cu) &&
                            m68k_fast_movel_imm_disp_dbf(cpu, max_cycles, op_pc, op))
                            continue;
                        if ((op == 0x2C1Du) && m68k_fast_sprite_pair_dbf(cpu, max_cycles, op_pc))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        goto do_move;
                    case 0x3:
                        if ((((op & 0xF1FFu) == 0x3038u) || ((op & 0xF1FFu) == 0x3039u)) &&
                            m68k_fast_move_wait_loop(cpu, max_cycles, op_pc, op))
                            continue;
                        if (((op & 0xFFF8u) == 0x33D8u) &&
                            m68k_fast_movew_postinc_abs_dbf(cpu, max_cycles, op_pc, op))
                            continue;
                        if (((op & 0xFFF8u) == 0x33C0u) &&
                            m68k_fast_movew_dn_abs_dbf(cpu, max_cycles, op_pc, op))
                            continue;
                        if (((op & 0xF1F8u) == 0x3018u) &&
                            m68k_fast_movew_copy_abs_dbf(cpu, max_cycles, op_pc, op))
                            continue;
                        if (((op & 0xF1F8u) == 0x3018u) &&
                            m68k_fast_add_stream_dbf(cpu, max_cycles, op_pc, op))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        goto do_move;

                    case 0x0:
                        if ((op == 0x0C39u) && m68k_fast_sprite_script_loop(cpu, max_cycles, op_pc, op))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        if (op & 0x0100u) {
                            if (((op & 0x0038u) != 0x0008u) && m68k_fast_bit(cpu, op, 1))
                                break;
                            exec_op(cpu, op, op_pc);
                        } else if ((op & 0xFE00u) == 0x0800u) {
                            if (!m68k_fast_bit(cpu, op, 0))
                                exec_op(cpu, op, op_pc);
                        } else if (!m68k_fast_imm(cpu, op)) {
                            exec_op(cpu, op, op_pc);
                        }
                        break;
                    case 0x4:
                        if ((op == 0x48E7u) && (op_pc == 0xCE10u) &&
                            m68k_fast_controller_read(cpu, max_cycles, op_pc))
                            continue;
                        if ((op == 0x46FCu) && m68k_fast_sr_jsr_idle_loop(cpu, max_cycles, op_pc))
                            continue;
                        if (((op == 0x4A38u) || (op == 0x4A39u) || (op == 0x4A79u)) &&
                            m68k_fast_tst_poll_loop(cpu, max_cycles, op_pc, op))
                            continue;
                        if ((op == 0x4E71u) && m68k_fast_nop_dbf_loop(cpu, max_cycles, op_pc))
                            continue;
                        if (((op & 0xFFF8u) == 0x4298u) &&
                            m68k_fast_clr_dbf_loop(cpu, max_cycles, op_pc, op))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        if (op == 0x4E75u) {
                            uint32_t sp = cpu->a[7];

                            cpu->a[7] = sp + 4;
                            cpu->pc = md_read32(sp);
                        } else if ((op == 0x4E71u) || (op == 0x4E70u)) {
                            /* NOP / RESET */
                        } else if (op == 0x46FCu) {
                            /* MOVE.W #imm,SR: hot in games whose main loop enables IRQs */
                            m68k_set_sr(cpu, fast_fetch16(cpu));
                        } else if (op == 0x44FCu) {
                            /* MOVE.W #imm,CCR */
                            uint16_t v = fast_fetch16(cpu);

                            cpu->sr = (cpu->sr & 0xFF00u) | (v & 0x001Fu);
                        } else if ((op & 0xFFF8u) == 0x4840u) {
                            int reg = op & 7;
                            uint32_t v = cpu->d[reg];

                            cpu->d[reg] = (v >> 16) | (v << 16);
                            set_logic_flags(cpu, cpu->d[reg], 2);
                        } else if ((op & 0xFF00u) == 0x4A00u) {
                            if (!m68k_fast_tst(cpu, op))
                                exec_op(cpu, op, op_pc);
                        } else if (((op & 0xFB80u) == 0x4880u) &&
                                   ((op & 0xFFF8u) != 0x4880u) && ((op & 0xFFF8u) != 0x48C0u)) {
                            do_movem(cpu, op);
                        } else if ((op & 0xF1C0u) == 0x41C0u) {
                            if (!m68k_fast_lea(cpu, op))
                                exec_op(cpu, op, op_pc);
                        } else if ((op & 0xF900u) == 0x4000u) {
                            if (!m68k_fast_unary_dn(cpu, op) &&
                                !(((op & 0xFF00u) == 0x4200u) && m68k_fast_clr(cpu, op)))
                                exec_op(cpu, op, op_pc);
                        } else if ((op & 0xFFF8u) == 0x4880u) {
                            int reg = op & 7;
                            uint32_t v = (uint32_t)(int32_t)(int8_t)cpu->d[reg];

                            set_dreg(cpu, reg, 1, v);
                            set_logic_flags(cpu, v, 1);
                        } else if ((op & 0xFFF8u) == 0x48C0u) {
                            int reg = op & 7;
                            uint32_t v = (uint32_t)(int32_t)(int16_t)cpu->d[reg];

                            set_dreg(cpu, reg, 2, v);
                            set_logic_flags(cpu, v, 2);
                        } else if (op == 0x4E72u) {
                            uint16_t sr = fast_fetch16(cpu);

                            m68k_set_sr(cpu, sr);
                            cpu->stopped = 1;
                        } else if ((op & 0xFFC0u) == 0x4E80u) {
                            uint32_t target;

                            if (m68k_fast_jump_target(cpu, op, &target)) {
                                uint32_t sp = cpu->a[7] - 4;

                                cpu->a[7] = sp;
                                md_write32(sp, cpu->pc);
                                cpu->pc = target;
                            } else {
                                exec_op(cpu, op, op_pc);
                            }
                        } else if ((op & 0xFFC0u) == 0x4EC0u) {
                            uint32_t target;

                            if (m68k_fast_jump_target(cpu, op, &target))
                                cpu->pc = target;
                            else
                                exec_op(cpu, op, op_pc);
                        } else {
                            exec_op(cpu, op, op_pc);
                        }
                        break;
                    case 0x5:
                        if (((op & 0xFFF8u) == 0x51C8u) && m68k_fast_dbf_self_loop(cpu, max_cycles, op_pc, op))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        if ((op & 0xF0F8u) == 0x50C8u) {
                            int cc = (op >> 8) & 0xF;
                            int reg = op & 7;
                            uint32_t base = cpu->pc;
                            int16_t disp = (int16_t)md_read16(base);

                            cpu->pc = base + 2;
                            cpu->cycles += 4;
                            if (!m68k_cond_fast(cpu, cc)) {
                                uint16_t val = (uint16_t)(cpu->d[reg] - 1u);

                                cpu->d[reg] = (cpu->d[reg] & 0xFFFF0000u) | val;
                                if (val != 0xFFFFu)
                                    cpu->pc = base + (int32_t)disp;
                            }
                        } else if ((op & 0x00C0u) == 0x00C0u) {
                            if (!m68k_fast_scc(cpu, op))
                                exec_op(cpu, op, op_pc);
                        } else if (!m68k_fast_addq(cpu, op)) {
                            exec_op(cpu, op, op_pc);
                        }
                        break;
                    case 0x6: {
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        int cc = (op >> 8) & 0xF;
                        uint8_t disp8 = (uint8_t)(op & 0xFFu);

                        if ((cc != 1) && (disp8 != 0)) {
                            if ((cc == 0) || m68k_cond_fast(cpu, cc))
                                cpu->pc += (int32_t)(int8_t)disp8;
                        } else if (cc == 1) {
                            if (disp8 == 0) {
                                uint32_t base = cpu->pc;
                                int16_t disp = (int16_t)fast_fetch16(cpu);
                                uint32_t sp = cpu->a[7] - 4;

                                cpu->a[7] = sp;
                                md_write32(sp, cpu->pc);
                                cpu->pc = base + (int32_t)disp;
                            } else {
                                uint32_t ret_pc = cpu->pc;
                                uint32_t sp = cpu->a[7] - 4;

                                cpu->a[7] = sp;
                                md_write32(sp, ret_pc);
                                cpu->pc = ret_pc + (int32_t)(int8_t)disp8;
                            }
                        } else if (disp8 == 0) {
                            uint32_t base = cpu->pc;
                            int16_t disp = (int16_t)fast_fetch16(cpu);

                            if ((cc == 0) || m68k_cond_fast(cpu, cc))
                                cpu->pc = base + (uint32_t)(int32_t)disp;
                        }
                        break;
                    }
                    case 0x7:
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        if (!(op & 0x0100u)) {
                            int reg = (op >> 9) & 7;
                            uint32_t val = (uint32_t)(int32_t)(int8_t)(op & 0xFFu);

                            cpu->d[reg] = val;
                            set_logic_flags(cpu, val, 2);
                        } else {
                            exec_op(cpu, op, op_pc);
                        }
                        break;
                    case 0x8:
                    case 0x9:
                    case 0xC:
                    case 0xD:
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        goto do_alu;
                    case 0xB:
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        if ((((op & 0xF1FFu) == 0xB078u) || ((op & 0xF1FFu) == 0xB079u) ||
                             ((op & 0xF1FFu) == 0xB0B9u)) &&
                            m68k_fast_cmp_wait_loop(cpu, max_cycles, op_pc, op))
                            break;
                        goto do_alu;
                    case 0xE:
                        if ((op == 0xE7F9u) && m68k_fast_idle_loop(cpu, max_cycles, op_pc))
                            continue;
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        if (!m68k_fast_shift_dn(cpu, op))
                            exec_op(cpu, op, op_pc);
                        break;
                    default:
                        cpu->cycles += 8;
                        cpu->pc += 2;
                        exec_op(cpu, op, op_pc);
                        break;
                }
                if (cpu->fault)
                    break;
                continue;
            do_move:
                if (!m68k_fast_move(cpu, op))
                    exec_op(cpu, op, op_pc);
                else if ((line == 1u) && ((op & 0xFFC0u) == 0x12C0u))
                    m68k_fast_move_byte_run(cpu, max_cycles, op);
                if (cpu->fault)
                    break;
                continue;
            do_alu:
                if (!m68k_fast_alu(cpu, op))
                    exec_op(cpu, op, op_pc);
                if (cpu->fault)
                    break;
                continue;
            }
        }
    }
}
