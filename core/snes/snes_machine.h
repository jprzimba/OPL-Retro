#ifndef OPL_SNES_MACHINE_H
#define OPL_SNES_MACHINE_H

#include <stdint.h>
#include <stddef.h>

/* Force inlining of the small hot helpers in the emulation core. */
#if defined(_MSC_VER)
	#define SNES_FORCEINLINE __forceinline
	#define SNES_NOINLINE __declspec(noinline)
	#define SNES_ALWAYSINLINE __forceinline
	#define SNES_ALIGN16 __declspec(align(16))
#elif defined(__GNUC__)
	#define SNES_FORCEINLINE inline
	#define SNES_NOINLINE __attribute__((noinline))
	#define SNES_ALWAYSINLINE inline __attribute__((always_inline))
	#define SNES_ALIGN16 __attribute__((aligned(16)))
#else
	#define SNES_FORCEINLINE inline
	#define SNES_ALWAYSINLINE inline
	#define SNES_ALIGN16
#endif

#if defined(_MSC_VER)
	#define SNES_LIKELY(x) (x)
	#define SNES_UNLIKELY(x) (x)
#else
	#define SNES_LIKELY(x) __builtin_expect(!!(x), 1)
	#define SNES_UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

/*
 * Internal contract of the SNES core.
 *
 * Ownership:
 *   snes.c       machine state, bus/memory map, DMA/HDMA, frame timing,
 *                joypad, ROM loader, audio ring drain/resample.
 *   cpu65816.c   65816 CPU core (executes from g_snes.cpu.budget).
 *   snes_ppu.c   PPU registers, VRAM/OAM/CGRAM, line renderer.
 *   spc700.c     SPC700 CPU, APU ports/timers, time-domain sync (apu_sync).
 *   s_dsp.c      S-DSP voices/envelopes/Gaussian/echo, pushes samples into
 *                g_snes.apu.ring (32 kHz stereo pairs).
 *   snes_ps2.c   OPL integration (pad, renderman, audsrv, archives).
 *
 * Rules for every subsystem:
 *   - All state lives in the g_snes singleton; no malloc in the core.
 *   - No floating point in hot paths; fixed point only.
 *   - snes_bus_read()/snes_bus_write() are the only path to memory/IO.
 *   - apu_sync() must run before the CPU touches $2140-$2143 and at every
 *     CPU segment boundary (snes.c does both; port helpers sync internally).
 */

/* ---------------------------------------------------------------------- */
/* Limits and timing constants (NTSC)                                      */
/* ---------------------------------------------------------------------- */

#define SNES_MAX_ROM_SIZE (8u * 1024u * 1024u)

/* Temporary diagnostic switch: 1 = skip S-DSP processing and audsrv output
 * (silent test build to measure non-audio frame cost).  Set to 0 to restore. */
#define SNES_TEST_SILENT_AUDIO 0

#define SNES_SCREEN_W 256 /* native SNES output width                  */
#define SNES_SCREEN_H 240 /* framebuffer/texture height                */
#define SNES_VISIBLE_H 224 /* visible NTSC lines rendered per frame     */

#define SNES_MASTER_CLOCK 21477272u /* master clock, Hz                      */
#define SNES_DOT_CYCLES 4 /* master cycles per PPU dot             */
#define SNES_DOTS_PER_LINE 341 /* dots per scanline                     */
#define SNES_SCANLINE_CYCLES (SNES_DOTS_PER_LINE * SNES_DOT_CYCLES) /* 1364  */
#define SNES_HBLANK_DOT 274 /* dot where H-Blank starts              */
#define SNES_LINES_PER_FRAME 262 /* NTSC scanlines per frame              */
#define SNES_VBLANK_LINE 225 /* first V-Blank scanline                */

#define SNES_SPC_CLOCK 1024000u /* SPC700 clock, Hz                      */
#define SNES_DSP_SAMPLE_RATE 32000u /* S-DSP stereo samples per second       */
#define SNES_AUDIO_RING_PAIRS 4096 /* audio ring, stereo pairs (power of 2) */

/* ---------------------------------------------------------------------- */
/* 65816 status flags (P register)                                         */
/* ---------------------------------------------------------------------- */

#define F65816_C 0x01 /* carry                                             */
#define F65816_Z 0x02 /* zero                                              */
#define F65816_I 0x04 /* IRQ disable                                        */
#define F65816_D 0x08 /* decimal mode                                       */
#define F65816_X 0x10 /* index width (1 = 8-bit); B flag in emulation mode  */
#define F65816_M 0x20 /* memory/accumulator width (1 = 8-bit)               */
#define F65816_V 0x40 /* overflow                                           */
#define F65816_N 0x80 /* negative                                           */

/* ---------------------------------------------------------------------- */
/* Joypad word ($4219:$4218 as a 16-bit little-endian value)               */
/* ---------------------------------------------------------------------- */

#define SNES_PAD_B 0x8000u
#define SNES_PAD_Y 0x4000u
#define SNES_PAD_SELECT 0x2000u
#define SNES_PAD_START 0x1000u
#define SNES_PAD_UP 0x0800u
#define SNES_PAD_DOWN 0x0400u
#define SNES_PAD_LEFT 0x0200u
#define SNES_PAD_RIGHT 0x0100u
#define SNES_PAD_A 0x0080u
#define SNES_PAD_X 0x0040u
#define SNES_PAD_L 0x0020u
#define SNES_PAD_R 0x0010u
#define SNES_PAD_ID 0x000Fu /* low nibble of a connected pad reads 0x0F     */

/* ---------------------------------------------------------------------- */
/* CPU - implemented in cpu65816.c                                         */
/* ---------------------------------------------------------------------- */

typedef struct
{
	/* 16-bit registers; A/X/Y high bytes are ignored while M/X = 1.      */
	uint16_t a, x, y;
	uint16_t s; /* stack pointer (emulation mode: high byte = 0x01)    */
	uint16_t dp; /* direct page                                         */
	uint16_t pc;
	uint8_t p; /* status flags                                         */
	uint8_t pbr; /* program bank                                         */
	uint8_t db; /* data bank                                            */
	uint8_t waiting; /* WAI: suspended until NMI/IRQ                     */
	uint8_t halted; /* STP: stopped permanently                         */
	uint8_t nmi_pending; /* set by snes.c on an NMI edge                   */
	uint8_t irq_line; /* level: 1 = IRQ asserted ($4211 flag)           */
	int32_t budget; /* master cycles left in the current segment      */
} Cpu65816;

/* ---------------------------------------------------------------------- */
/* PPU - implemented in snes_ppu.c (extra fields may be added here)        */
/* ---------------------------------------------------------------------- */

typedef struct
{
	/* write-only registers */
	uint8_t inidisp; /* $2100: forced blank + brightness               */
	uint8_t obsel; /* $2101: OBJ name base/select/size               */
	uint8_t bgmode; /* $2105                                          */
	uint8_t mosaic; /* $2106                                          */
	uint8_t bg_sc[4]; /* $2107-$210A: tilemap addr + size               */
	uint8_t bg_nba[2]; /* $210B-$210C: tile data character addresses     */
	uint16_t bg_hofs[4]; /* $210D/0F/11/13: 9-bit scroll, latch resolved   */
	uint16_t bg_vofs[4];
	uint16_t m7sel; /* $211A                                          */
	uint16_t m7a, m7b, m7c, m7d, m7x, m7y; /* $211B-$2120                */
	uint8_t vmain; /* $2115: VRAM address increment mode             */
	uint16_t vmadd; /* $2116/$2117: VRAM address                      */
	uint16_t oamadd; /* $2102/$2103: OAM address (bit15 = priority rot) */
	uint8_t cgadd; /* $2121: CGRAM address                           */
	uint8_t w12sel, w34sel, wobjsel; /* $2123-$2125: window settings      */
	uint8_t wh0, wh1, wh2, wh3; /* $2126-$2129: window boundaries    */
	uint8_t wbglog, wobjlog; /* $212A/$212B: window logic         */
	uint8_t tm, ts, tmw, tsw; /* $212C-$212F: layer enable/windows */
	uint8_t cgwsel, cgadsub; /* $2130/$2131: colour math          */
	uint8_t setini; /* $2133                              */

	/* PPU memory */
	SNES_ALIGN16 uint8_t vram[0x10000]; /* 64 KB                                       */
	uint8_t oam[0x220]; /* 544 bytes                                   */
	uint16_t cgram[256]; /* 15-bit colours                              */

	/* read buffers and latches */
	uint16_t vmread; /* $2139/$213A VRAM read buffer                */
	uint8_t oam_read; /* $2138                                       */
	uint8_t cg_read; /* $213B                                       */
	uint8_t ppu1_latch; /* $2137 latched H counter (low byte side)     */
	uint8_t ppu2_latch; /* $2137 latched V counter (low byte side)     */
	uint8_t stat77, stat78; /* $213E/$213F                                 */
	uint8_t h_latch_hi, v_latch_hi; /* counter latch high bits             */

	/* write-latch state */
	uint8_t scroll_flip; /* shared flip-flop for $210D-$2114            */
	uint8_t m7_flip; /* flip-flop for $211B-$2120                   */
	uint8_t oam_flip; /* flip-flop for $2102/$2103                   */
	uint8_t cg_flip; /* flip-flop for $2121 (2-write colours)       */
	uint8_t vm_flip; /* flip-flop for $2116/$2117                   */

	/* frame/render state (extend as needed) */
	uint8_t frame_odd;
	uint8_t obj_first; /* first sprite for priority rotation          */
	uint8_t bg3_priority; /* BGMODE.3 latch for mode 1                   */
} SnesPpu;

/* ---------------------------------------------------------------------- */
/* APU (SPC700 + S-DSP) - spc700.c and s_dsp.c (extra fields may be added) */
/* ---------------------------------------------------------------------- */

typedef struct
{
	uint8_t ram[0x10000]; /* ARAM (64 KB; IPL ROM overlays $FFC0-$FFFF)   */

	/* SPC700 core */
	uint16_t pc;
	uint8_t a, x, y, sp, psw;
	uint8_t stopped; /* STOP executed                                 */
	uint8_t waiting; /* WAIT executed                                 */

	/* SPC I/O and CPU-visible ports */
	uint8_t control; /* $F1                                           */
	uint8_t ipl_enable; /* $F1.7                                         */
	uint8_t dsp_addr; /* $F2                                           */
	uint8_t aux_port; /* $F3                                           */
	uint8_t timer_div[3]; /* $FA-$FC reload values                         */
	uint8_t timer_cnt[3]; /* internal 8-bit timer counters                 */
	uint8_t timer_pre[3]; /* prescaler counters                            */
	uint32_t spc_total; /* total SPC cycles since reset (wraps) */
	uint32_t timer_pos; /* SPC cycle count the timers have been advanced to */
	uint8_t cpu_to_spc[4]; /* CPU $2140-$2143 -> SPC $F4-$F7                */
	uint8_t spc_to_cpu[4]; /* SPC $F4-$F7 -> CPU $2140-$2143                */

	/* time-domain sync (owned by spc700.c) */
	uint64_t apu_time; /* master cycles already given to the APU        */
	uint64_t spc_acc; /* master -> SPC cycle accumulator               */

	/* S-DSP (owned by s_dsp.c; extend as needed) */
	uint8_t dsp_regs[128];
	int32_t dsp_cycle_acc; /* SPC cycles toward the next sample (32)     */
	int32_t dsp_sample_num; /* sample counter (noise clock, etc.)         */
	uint32_t dsp_noise; /* 15-bit noise LFSR                          */
	uint32_t dsp_pitch_cnt[8]; /* per-voice pitch phase                    */
	int16_t dsp_out_hist[8][4]; /* per-voice output history (Gaussian)    */
	int16_t dsp_brr_hist[8][4]; /* per-voice BRR decode history           */
	int16_t dsp_pool[8][8]; /* two decoded BRR blocks (8 samples) */
	uint16_t dsp_brr_addr[8]; /* per-voice current BRR block address    */
	uint8_t dsp_brr_off[8]; /* per-voice nibble position in block     */
	uint8_t dsp_env_state[8]; /* per-voice envelope state               */
	int16_t dsp_env_value[8]; /* per-voice envelope level (0..32767)    */
	uint16_t dsp_env_timer[8]; /* per-voice envelope phase timer         */
	int16_t dsp_echo_hist[8][2]; /* FIR tap history [tap][channel]         */
	uint16_t dsp_echo_wpos; /* echo write position (word offset)      */
	uint16_t dsp_echo_len; /* echo region length (words)             */
	uint16_t dsp_echo_timer; /* samples until the next echo block      */
	/* incremental rate counters (avoid the per-sample modulo) and the
	 * deferred DSP cycle budget flushed once per apu_sync() */
	uint16_t dsp_env_wait[8];
	uint16_t dsp_noise_wait;
	uint16_t dsp_pending; /* unused: pending = spc_total - dsp_done_total */
	int32_t spc_budget; /* pending SPC cycles in the current apu_sync() */
	uint32_t dsp_done_total; /* spc_total already given to the DSP */
	uint8_t dsp_env_rate[8];
	uint8_t dsp_noise_rate;
	int16_t dsp_last_out[2]; /* last mixed output (for echo/feedback)  */
	/* cached per-voice envelope parameters (rebuilt on register writes) */
	uint8_t dsp_env_direct[8]; /* GAIN mode 0-3: constant envelope */
	int16_t dsp_env_direct_val[8];
	uint8_t dsp_brr_end[8]; /* current BRR block ends the sample without loop */
	uint8_t dsp_silent_mask; /* bit v: release+env 0, skip voice */
	uint8_t dsp_echo_dirty; /* EON was ever nonzero: keep echo state */
	uint8_t dsp_dirty; /* a DSP register was written in this sync */
	uint32_t dsp_sync_start; /* spc_total at the current apu_sync entry */
	uint8_t dsp_cfg_adsr[8];
	uint8_t dsp_cfg_attack_rate[8];
	uint8_t dsp_cfg_decay_rate[8];
	uint8_t dsp_cfg_sustain_rate[8];
	uint8_t dsp_cfg_sustain_level[8];
	uint8_t dsp_cfg_gain_mode[8];
	uint8_t dsp_cfg_gain_rate[8];
	int16_t dsp_cfg_gain_level[8];
	int16_t dsp_cfg_attack_step[8];
	int8_t dsp_vol_l[8];
	int8_t dsp_vol_r[8];
	uint16_t dsp_cfg_pitch[8];

	/* 32 kHz stereo output ring (pairs of int16: L, R) */
	int16_t ring[SNES_AUDIO_RING_PAIRS * 2];
	uint32_t ring_r; /* pair index drained by snes_sound_generate     */
	uint32_t ring_w; /* pair index written by the DSP                 */
} SnesApu;

/* ---------------------------------------------------------------------- */
/* Machine                                                                 */
/* ---------------------------------------------------------------------- */

typedef struct
{
	Cpu65816 cpu;
	SnesPpu ppu;
	SnesApu apu;

	/* cartridge (rom buffer is owned by the caller of snes_load_rom)      */
	uint8_t* rom;
	uint32_t rom_size; /* bytes after any copier-header strip            */
	uint32_t rom_mask; /* power-of-two mask, or 0 when size is not POT   */
	uint8_t lorom; /* 1 = LoROM mapping, 0 = HiROM                   */
	uint8_t has_sram;
	uint32_t sram_size;
	uint8_t sram[0x8000];

	/* main RAM */
	uint8_t wram[0x20000];

	/* CPU-side I/O */
	uint8_t nmitimen; /* $4200                                          */
	uint8_t nmi_flag; /* $4210 bit 7 (set at vblank start, cleared on read) */
	uint8_t irq_flag; /* $4211 bit 7 (H/V timer flag, cleared on read)  */
	uint8_t memsel; /* $420D FastROM waitstate control                */
	uint16_t htime; /* $4207/$4208 in dots                            */
	uint16_t vtime; /* $4209/$420A in scanlines                       */
	uint8_t wrmpya; /* $4202                                          */
	uint8_t wrmpyb; /* $4203                                          */
	uint16_t wrdiv; /* $4204/$4205                                    */
	uint8_t wrdivb; /* $4206                                          */
	uint16_t rddiv; /* $4214/$4215 division quotient                  */
	uint16_t rdmpy; /* $4216/$4217 product/remainder                  */
	uint32_t wram_addr; /* $2181-$2183 WRAM port address (17 bit)         */
	uint16_t joy[4]; /* $4218-$421F auto-joypad results                */
	uint16_t pad_state; /* buttons set by snes_set_pad()                  */
	uint64_t joy_busy_until; /* master time until the auto read finishes   */
	uint16_t pad_shift; /* manual joypad shift register ($4016/$4017)     */
	uint8_t pad_strobe; /* manual joypad strobe level                     */

	/* DMA / HDMA ($4300-$437F + $420B/$420C) */
	uint8_t dmap[8], bbad[8], a1b[8], dasb[8], ntrl[8];
	uint16_t a1t[8], das[8], a2a[8];
	uint8_t hdma_enable; /* $420C                                   */
	uint8_t hdma_completed[8]; /* runtime state                           */
	uint8_t hdma_do_transfer[8]; /* runtime state                           */
	uint8_t hdma_line_count[8]; /* lines left in the current table entry   */
	uint8_t hdma_repeat[8]; /* 1 = transfer on every line of the entry */

	/* frame timing (owned by snes.c) */
	uint32_t line; /* current scanline 0..261                       */
	uint32_t hdot; /* approximate dot for $2137 counter reads       */
	uint64_t master_time; /* master cycles since reset                     */
	int32_t cpu_budget; /* alias helper: same value as cpu.budget        */

	/* frame output (set by snes_run_frame) */
	uint16_t* fb;
	int fb_stride;

	/* 32 kHz -> 48 kHz output resampler (owned by snes.c) */
	int16_t rs_in[2]; /* first sample of the current input pair         */
	int16_t rs_next[2]; /* second sample of the current input pair        */
	uint8_t rs_state; /* 0=need A, 1=need B, 2/3 = interpolating        */

	uint8_t open_bus; /* last byte driven on the bus                   */
} SnesMachine;

extern SnesMachine g_snes;

/* Optional per-section EE cycle profiling (enabled while the diagnostics
 * overlay is visible).  Values are raw COP0 cycle counts; 0 on non-EE. */
extern uint8_t snes_prof_on;
extern uint32_t snes_prof_ppu;
extern uint32_t snes_prof_cpu;
extern uint32_t snes_prof_apu;
extern uint32_t snes_prof_ppu_bg;
extern uint32_t snes_prof_ppu_comp;
extern uint32_t snes_prof_ppu_obj;
extern uint32_t snes_prof_dsp;

/* ---------------------------------------------------------------------- */
/* snes.c - bus, timing, DMA/HDMA, frame loop, ROM loader                  */
/* ---------------------------------------------------------------------- */

/* Parses the ROM image in place: strips an optional 512-byte copier
 * header, detects LoROM/HiROM and SRAM size, then resets the machine.
 * g_snes.rom points into the caller's buffer (which must stay alive).
 * Returns NULL on success or a static error description. */
const char* snes_load_rom(const uint8_t* data, uint32_t size);

void snes_machine_reset(void);

/* Full CPU address: (bank << 16) | offset. */
uint8_t snes_bus_read(uint32_t address);
void snes_bus_write(uint32_t address, uint8_t value);

/* Runs one video frame (262 scanlines) into the caller's framebuffer
 * (BGR555 with bit 15 set), stride in pixels. */
void snes_run_frame(uint16_t* framebuffer, int stride);

/* Updates the pad state (SNES_PAD_* bits); latched by auto-joy at vblank. */
void snes_set_pad(uint16_t buttons);

/* Drains the 32 kHz ring, resamples to 48 kHz stereo and writes at most
 * max_pairs. Returns the exact pair count for this frame (timing
 * accumulator: ~798/799 at 60.0988 Hz), never exceeds max_pairs. */
uint32_t snes_sound_generate(int16_t* out, uint32_t max_pairs);

/* ---------------------------------------------------------------------- */
/* cpu65816.c                                                              */
/* ---------------------------------------------------------------------- */

void cpu65816_reset(void);
void cpu65816_memsel_changed(void);

/* Executes instructions until g_snes.cpu.budget <= 0 (or halted/waiting).
 * Handles NMI/IRQ entry between instructions and charges entry time to
 * the budget. */
void cpu65816_run(void);

/* ---------------------------------------------------------------------- */
/* snes_ppu.c                                                              */
/* ---------------------------------------------------------------------- */

void ppu_reset(void);

/* Refreshes the scratchpad tables at the start of every frame. */
void ppu_frame_begin(void);

/* Defers visible line rendering to VBlank so CPU/SPU and PPU working sets
 * do not thrash each other's caches across scanlines. */
void ppu_defer_begin_frame(void);
void ppu_line_begin(int line);
void ppu_defer_vblank(void);

/* reg: 0x00-0x3F maps to $2100-$213F. */
void ppu_write(uint8_t reg, uint8_t value);
uint8_t ppu_read(uint8_t reg);

/* Renders visible line (0 .. SNES_VISIBLE_H-1) at g_snes.fb[line *
 * g_snes.fb_stride] using the current register state. */
void ppu_render_line(int line);

/* ---------------------------------------------------------------------- */
/* spc700.c                                                                */
/* ---------------------------------------------------------------------- */

void spc_reset(void);

/* Runs the APU forward until it matches g_snes.master_time (converts the
 * master delta to SPC cycles, executes SPC700 instructions; the SPC core
 * calls dsp_run() every instruction). */
void apu_sync(void);

/* Forced variant used at the end of the frame: ignores the small-delta
 * threshold so no master time is ever left unprocessed between frames. */
void apu_sync_force(void);

/* Runs any S-DSP samples still queued by deferred apu_sync() calls. */
void apu_flush_dsp(void);

/* CPU access to $2140+port; both sync the APU first. */
void apu_port_write(int port, uint8_t value);
uint8_t apu_port_read(int port);

/* ---------------------------------------------------------------------- */
/* s_dsp.c                                                                 */
/* ---------------------------------------------------------------------- */

void dsp_reset(void);

/* Advances the DSP by spc_cycles SPC700 cycles; one stereo pair is
 * pushed into g_snes.apu.ring every 32 cycles (32 kHz). */
void dsp_run(int spc_cycles);

/* reg: 0x00-0x7F (DSP register file, accessed through $F2/$F3). */
uint8_t dsp_read(uint8_t reg);
void dsp_write(uint8_t reg, uint8_t value);

#endif
