#ifndef OPL_MAME_CPS1_H
#define OPL_MAME_CPS1_H

#include <stddef.h>
#include <stdint.h>

#define CPS1_SCREEN_WIDTH 384
#define CPS1_SCREEN_HEIGHT 224
#define CPS1_PALETTE_ENTRIES 0xc00
#define CPS1_GFX_SIZE 0x400000
#define CPS1_GFX_MAX_SIZE 0x600000
#define CPS1_MAIN_ROM_SIZE 0x200000
#define CPS1_SOUND_ROM_SIZE 0x28000
#define CPS1_Z80_OPCODE_SIZE 0x8000
#define CPS1_SAMPLE_ROM_SIZE 0x200000
#define CPS1_SAMPLE_ROM_MAX_SIZE 0x400000

#define FLAG_C 0x0001
#define FLAG_V 0x0002
#define FLAG_Z 0x0004
#define FLAG_N 0x0008
#define FLAG_X 0x0010
#define SR_S 0x2000
#define SR_T 0x8000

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

enum {
	CPS1_KABUKI_DINO = 0,
	CPS1_KABUKI_WOF,
	CPS1_KABUKI_PUNISHER,
	CPS1_KABUKI_SLAMMAST
};

typedef struct
{
	int16_t cpsb_addr;
	int16_t cpsb_value;
	int16_t mult_factor1;
	int16_t mult_factor2;
	int16_t mult_result_lo;
	int16_t mult_result_hi;
	int16_t layer_control;
	int16_t priority[4];
	int16_t palette_control;
	uint16_t layer_enable_mask[5];
	uint8_t kabuki_id;
	uint16_t sprite_max_code;
	uint16_t layer2_max_code;
	uint16_t layer3_max_code;
} Cps1MachineConfig;

typedef struct
{
	M68K cpu;

	uint8_t* main_rom;
	uint32_t main_rom_size;
	uint8_t* gfx_rom;
	uint32_t gfx_rom_size;
	uint8_t* sound_rom;
	uint32_t sound_rom_size;
	uint8_t* sound_raw;
	uint8_t* sample_rom;
	uint32_t sample_rom_size;
	uint8_t* sound_opcodes;
	uint32_t sound_opcodes_size;
	const Cps1MachineConfig* config;

	uint8_t workram[0x10000];
	uint16_t gfxram[0x18000];
	uint16_t cps_a_regs[32];
	uint16_t cps_b_regs[32];
	uint16_t obj_buf[0x400];
	uint8_t qsound_shared[2][0x1000];
	uint16_t palette_rgb[CPS1_PALETTE_ENTRIES];

	uint8_t input_system;
	uint16_t input_players;
	uint8_t input_p2;
	uint8_t input_p3;
	uint8_t input_extra;
	uint8_t dsw[3];

	uint32_t obj_word_base;
	uint32_t scroll_word_base[3];
	uint32_t other_word_base;
	int scroll_x[3];
	int scroll_y[3];
	int star_x[2];
	int star_y[2];
	int layer_enabled[3];
	uint16_t layer_control;
	uint16_t video_control;
	uint8_t flip_screen;

	uint8_t eeprom_cs;
	uint8_t eeprom_clk;
	uint8_t eeprom_di;
	uint8_t eeprom_do;
	uint8_t eeprom_state;
	uint8_t eeprom_bits;
	uint8_t eeprom_addr;
	uint8_t eeprom_op;
	uint32_t eeprom_accum;
	uint32_t eeprom_shift;
	uint8_t eeprom_data[128];

	uint32_t frame_count;
	int fault;
} Cps1State;

extern Cps1State g_cps1;

/* Machine and CPU */
int cps1_alloc_roms(void);
void cps1_free_roms(void);
void cps1_reset(void);
void cps1_run_frame(void);
void cps1_set_input(uint8_t in0, uint16_t in1, uint8_t in2, uint8_t in3, uint8_t extra);

uint8_t cps1_read8(uint32_t address);
uint16_t cps1_read16(uint32_t address);
uint32_t cps1_read32(uint32_t address);
void cps1_write8(uint32_t address, uint8_t value);
void cps1_write16(uint32_t address, uint16_t value);
void cps1_write32(uint32_t address, uint32_t value);

void cps1_m68k_reset(void);
void cps1_m68k_set_irq(int level);
void cps1_m68k_run(int max_cycles);

/* ROM set loading (CPS1 QSound sets) */
uint32_t cps1_crc32(const uint8_t* data, uint32_t size);
void cps1_romset_begin(void);
void cps1_romset_set_target(const char* set_name);
const char* cps1_romset_parent(const char* set_name);
int cps1_romset_add(const uint8_t* data, uint32_t size);
int cps1_romset_finish(void);
const char* cps1_romset_name(void);
uint32_t cps1_romset_found_count(void);
uint32_t cps1_romset_required_count(void);

/* CPS1 video */
void cps1_video_reset(void);
void cps1_video_decode_gfx_rom(void);
void cps1_update_video_bases(void);
void cps1_latch_sprites(void);
void cps1_rebuild_palette(void);
void cps1_render_frame(uint16_t* framebuffer, int stride);

/* CPS1 QSound audio */
void cps1_qsound_decode_opcodes(void);
void cps1_qsound_reset(void);
void cps1_qsound_run_cycles(int z80_cycles);
void cps1_qsound_end_frame(void);
void cps1_qsound_fill_audio(int16_t* out, int frames);

/* Optional PS2-side profiling (enabled while the diagnostics overlay is shown). */
extern int cps1_profile_enabled;
extern uint64_t cps1_profile_m68k;
extern uint64_t cps1_profile_z80;
extern uint64_t cps1_profile_dsp;

#endif
