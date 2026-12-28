#ifndef OPL_MEGADRIVE_MD_H
#define OPL_MEGADRIVE_MD_H

#include <stdint.h>
#include <stddef.h>

#define MD_MAX_ROM_SIZE (16 * 1024 * 1024)

#define MD_SCREEN_MAX_W 320
#define MD_SCREEN_MAX_H 240

#define FLAG_C 0x0001
#define FLAG_V 0x0002
#define FLAG_Z 0x0004
#define FLAG_N 0x0008
#define FLAG_X 0x0010
#define SR_S   0x2000
#define SR_T   0x8000

typedef struct
{
    uint32_t d[8];
    uint32_t a[8];
    uint32_t usp;
    uint32_t pc;
    uint32_t sr;
    int stopped;
    int pending_irq;
    int cycles;
    int halted;
    int fault;
    int fault_vector;
    uint32_t fault_pc;
    uint16_t fault_opcode;
} M68K;

typedef struct
{
    uint8_t regs[0x20];
    uint32_t addr;
    uint8_t code;
    uint8_t latch;
    uint8_t status;
    uint8_t read_buffer;
    uint8_t dma_fill_pending;
    uint8_t vblank_active;
    uint8_t scanline;
    uint8_t hint_counter;
    uint8_t hblank_flag;
    uint8_t field;
} MDVDP;

typedef struct
{
    M68K cpu;
    MDVDP vdp;

    uint8_t ram[0x10000];
    uint8_t zram[0x2000];
    uint8_t vram[0x10000];
    uint16_t cram[64];
    uint16_t vsram[40];

    uint8_t *rom;
    uint32_t rom_size;
    uint32_t rom_mask;
    uint8_t rom_no_mirror;
    uint8_t mapper_ssf2;
    uint32_t rom_seg[64];
    uint8_t *rom_seg_ptr[64];

    uint8_t io_data[3];
    uint8_t io_ctrl[3];
    uint8_t z80_bus_req;
    uint8_t z80_bus_released;
    uint8_t z80_reset;
    uint16_t z80_bank;
    uint16_t pad1;
    uint16_t pad2;

    uint8_t pad_th_phase[2];
    uint32_t pad_last_write[2];
    uint32_t frame_cycle;
    uint32_t io_cycle_base;
    uint8_t last_io_value;
    uint16_t vdp_hv;
} MDState;

extern MDState g_md;

void md_machine_reset(void);
uint8_t md_read8(uint32_t address);
uint16_t md_read16(uint32_t address);
uint32_t md_read32(uint32_t address);
void md_write8(uint32_t address, uint8_t value);
void md_write16(uint32_t address, uint16_t value);
void md_write32(uint32_t address, uint32_t value);

void vdp_reset(void);
uint16_t vdp_read_data(void);
void vdp_write_data(uint16_t value);
uint16_t vdp_read_ctrl(void);
void vdp_write_ctrl(uint16_t value);
void vdp_get_palette(uint16_t *palette);
void vdp_render_frame(uint8_t *framebuffer, int stride);
int vdp_get_width(void);
int vdp_get_height(void);

void m68k_reset(void);
void m68k_run(int max_cycles);
void m68k_set_irq(int level);
void md_vdp_data_port(uint16_t value);

void md_run_frame(uint8_t *framebuffer, int stride);

#endif
