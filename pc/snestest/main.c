/*
 * Host test harness for the OPL SNES core.
 *
 * Runs a ROM headless, dumps PPM frames and a 48 kHz WAV so the core can be
 * validated on the PC before it is built for the PlayStation 2.
 *
 *   snestest <rom.smc|rom.sfc> [-n frames] [-d every] [-o prefix] [-w out.wav] [-v]
 *                                  [-t start:count] [-m addr:len@frame] [-wr addr:len@frame]
 *
 *   -n   number of frames to run (default 240)
 *   -d   dump a PPM every N frames (0 = never, default 60)
 *   -o   output prefix for the PPM files (default "frame")
 *   -w   write the audio stream to a WAV file
 *   -v   print the machine state after every frame
 *   -t   trace CPU instructions starting at frame `start` (needs SNES_CPU_TRACE)
 *   -m   hex-dump `len` bytes at `addr` after frame `frame`
 *   -wr  trace writes to [addr, addr+len) from frame `frame` (SNES_BUS_TRACE)
 *   -i   hold SNES pad `mask` (hex) for `duration` frames starting at `frame`
 */

#include "../../core/snes/snes_machine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t s_fb[SNES_SCREEN_W * SNES_SCREEN_H];
static int16_t s_audio[8192 * 2];
static FILE* s_wav;
static unsigned int s_wav_bytes;
static int s_verbose;
#ifdef SNES_BUS_TRACE
static uint32_t s_wr_base = 0;
static uint32_t s_wr_len = 0;
static int s_wr_frame = -1;
static int s_cur_frame = 0;

void snes_bus_trace_write(uint32_t address, uint8_t value) {
	if ((s_wr_frame < 0) || (s_cur_frame < s_wr_frame)) {
		return;
	}
	if ((address < s_wr_base) || (address >= s_wr_base + s_wr_len)) {
		return;
	}
	printf("W %06X <- %02X f=%d pc=%02X:%04X line=%u dot=%u%s\n", address, value, s_cur_frame, g_snes.cpu.pbr, g_snes.cpu.pc, g_snes.line, g_snes.hdot, g_snes.cpu.waiting ? " WAI" : "");
	fflush(stdout);
}
#endif
static int s_dump_addr = -1;
static unsigned int s_dump_len = 64;
static int s_dump_frame = -1;

#define MAX_PAD_EVENTS 16
typedef struct {
	int frame;
	int duration;
	uint16_t mask;
} PadEvent;
static PadEvent s_pad_events[MAX_PAD_EVENTS];
static int s_pad_event_count;

static uint16_t pad_state_for_frame(int frame) {
	uint16_t mask = 0;

	for (int i = 0; i < s_pad_event_count; i++) {
		if (frame >= s_pad_events[i].frame && frame < s_pad_events[i].frame + s_pad_events[i].duration) {
			mask |= s_pad_events[i].mask;
		}
	}
	return mask;
}

/* Raw memory peek for the -m dump option (no I/O side effects). */
static uint8_t mem_peek(uint32_t addr) {
	uint32_t bank = (addr >> 16) & 0xFF;
	uint32_t off = addr & 0xFFFF;
	uint32_t a;

	if (bank == 0x7E || bank == 0x7F) {
		return g_snes.wram[(bank == 0x7F) ? (0x10000u + off) : off];
	}
	if (bank <= 0x3F || (bank >= 0x80 && bank <= 0xBF)) {
		if (off < 0x2000) {
			return g_snes.wram[off];
		}
		if (off >= 0x6000 && off < 0x8000 && g_snes.has_sram) {
			return g_snes.sram[off & (g_snes.sram_size - 1)];
		}
		if (off < 0x8000) {
			return 0;
		}
	}
	if (!g_snes.rom) {
		return 0;
	}
	a = g_snes.lorom ? (((bank & 0x7F) << 15) | (off & 0x7FFF)) : (((bank & 0x3F) << 16) | (off & 0xFFFF));
	if (g_snes.rom_mask) {
		a &= g_snes.rom_mask;
	} else if (a >= g_snes.rom_size) {
		a %= g_snes.rom_size;
	}
	return g_snes.rom[a];
}

static void dump_mem(int frame) {
	unsigned int i;

	printf("MEM %06X (%u bytes) @ frame %d\n", s_dump_addr, s_dump_len, frame);
	for (i = 0; i < s_dump_len; i += 16) {
		unsigned int j;
		char line[80];
		int p = snprintf(line, sizeof(line), "  %06X:", (uint32_t)(s_dump_addr + i));

		for (j = 0; (j < 16) && (i + j < s_dump_len); j++) {
			p += snprintf(line + p, sizeof(line) - (size_t)p, " %02X", mem_peek((uint32_t)(s_dump_addr + i + j)));
		}
		printf("%s\n", line);
	}
	fflush(stdout);
}

#ifdef SNES_CPU_TRACE
int g_snes_trace_on = 0;
static int s_trace_start = -1;
static unsigned long s_trace_count = 0;

/* Side-effect free peek used by the trace (never touches I/O). */
static uint8_t trace_peek(uint32_t addr) {
	uint32_t bank = (addr >> 16) & 0xFF;
	uint32_t off = addr & 0xFFFF;
	uint32_t a;

	if (!g_snes.rom) {
		return 0;
	}
	if (bank == 0x7E || bank == 0x7F) {
		return g_snes.wram[(bank == 0x7F) ? (0x10000u + off) : off];
	}
	if (bank <= 0x3F || (bank >= 0x80 && bank <= 0xBF)) {
		if (off < 0x2000) {
			return g_snes.wram[off];
		}
		if (off < 0x8000) {
			return 0;
		}
	}
	a = g_snes.lorom ? (((bank & 0x7F) << 15) | (off & 0x7FFF)) : (((bank & 0x3F) << 16) | off);
	if (g_snes.rom_mask) {
		a &= g_snes.rom_mask;
	} else if (a >= g_snes.rom_size) {
		a %= g_snes.rom_size;
	}
	return g_snes.rom[a];
}

void snes_cpu_trace(uint8_t opcode, uint32_t address, const Cpu65816* c) {
	printf("T %06X: %02X %02X %02X  A=%04X X=%04X Y=%04X S=%04X D=%04X P=%02X%s%s\n", address, opcode, trace_peek(address + 1), trace_peek(address + 2), c->a, c->x, c->y, c->s, c->dp, c->p, c->waiting ? " WAI" : "", c->halted ? " STP" : "");
	fflush(stdout);
	if (s_trace_count > 0 && --s_trace_count == 0) {
		g_snes_trace_on = 0;
	}
}
#endif

static void print_state(int frame) {
	printf("f=%4d pc=%02X:%04X p=%02X sp=%04X dp=%04X | inidisp=%02X bgmode=%02X tm=%02X ts=%02X "
	       "nmitimen=%02X hdma=%02X vmadd=%04X cgadd=%02X oamadd=%04X line=%u joy=%04X ring=%u/%u spc=%04X\n",
	       frame, g_snes.cpu.pbr, g_snes.cpu.pc, g_snes.cpu.p, g_snes.cpu.s, g_snes.cpu.dp, g_snes.ppu.inidisp, g_snes.ppu.bgmode, g_snes.ppu.tm, g_snes.ppu.ts, g_snes.nmitimen, g_snes.hdma_enable, g_snes.ppu.vmadd, g_snes.ppu.cgadd, g_snes.ppu.oamadd, g_snes.line, g_snes.joy[0], g_snes.apu.ring_r, g_snes.apu.ring_w, g_snes.apu.pc);
	printf("   cfg tm=%02X ts=%02X tmw=%02X tsw=%02X bgsc=%02X,%02X,%02X,%02X nba=%02X,%02X w12=%02X w34=%02X wob=%02X wh=%02X,%02X,%02X,%02X wlog=%02X,%02X cgw=%02X cgad=%02X setini=%02X inidisp=%02X obsel=%02X bg3p=%d mos=%02X hdmad=%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X\n", g_snes.ppu.tm, g_snes.ppu.ts, g_snes.ppu.tmw, g_snes.ppu.tsw, g_snes.ppu.bg_sc[0], g_snes.ppu.bg_sc[1], g_snes.ppu.bg_sc[2], g_snes.ppu.bg_sc[3], g_snes.ppu.bg_nba[0], g_snes.ppu.bg_nba[1], g_snes.ppu.w12sel, g_snes.ppu.w34sel, g_snes.ppu.wobjsel, g_snes.ppu.wh0, g_snes.ppu.wh1, g_snes.ppu.wh2, g_snes.ppu.wh3, g_snes.ppu.wbglog, g_snes.ppu.wobjlog, g_snes.ppu.cgwsel, g_snes.ppu.cgadsub, g_snes.ppu.setini, g_snes.ppu.inidisp, g_snes.ppu.obsel, (int)g_snes.ppu.bg3_priority, g_snes.ppu.mosaic, g_snes.dmap[0], g_snes.dmap[1], g_snes.dmap[2], g_snes.dmap[3], g_snes.dmap[4], g_snes.dmap[5], g_snes.dmap[6], g_snes.dmap[7]);
}

static void wav_open(const char* path) {
	unsigned char hdr[44];

	s_wav = fopen(path, "wb");
	if (!s_wav) {
		fprintf(stderr, "cannot write %s\n", path);
		return;
	}
	memset(hdr, 0, sizeof(hdr));
	memcpy(hdr + 0, "RIFF", 4);
	memcpy(hdr + 8, "WAVE", 4);
	memcpy(hdr + 12, "fmt ", 4);
	hdr[16] = 16; /* fmt chunk size */
	hdr[20] = 1; /* PCM */
	hdr[22] = 2; /* stereo */
	hdr[24] = 0x80; /* sample rate 48000 = 0x0000BB80 */
	hdr[25] = 0xBB;
	hdr[26] = 0x00;
	hdr[27] = 0x00;
	hdr[28] = 0x00; /* byte rate 192000 = 0x0002EE00 */
	hdr[29] = 0xEE;
	hdr[30] = 0x02;
	hdr[31] = 0x00;
	hdr[32] = 4; /* block align */
	hdr[33] = 0x00;
	hdr[34] = 16; /* bits per sample */
	hdr[35] = 0x00;
	memcpy(hdr + 36, "data", 4);
	fwrite(hdr, 1, 44, s_wav);
}

static void wav_close(void) {
	unsigned char n[4];

	if (!s_wav) {
		return;
	}
	n[0] = (unsigned char)(s_wav_bytes);
	n[1] = (unsigned char)(s_wav_bytes >> 8);
	n[2] = (unsigned char)(s_wav_bytes >> 16);
	n[3] = (unsigned char)(s_wav_bytes >> 24);
	fseek(s_wav, 4, SEEK_SET); /* RIFF chunk size */
	{
		uint32_t riff = s_wav_bytes + 36;

		n[0] = (unsigned char)(riff);
		n[1] = (unsigned char)(riff >> 8);
		n[2] = (unsigned char)(riff >> 16);
		n[3] = (unsigned char)(riff >> 24);
		fwrite(n, 1, 4, s_wav);
	}
	fseek(s_wav, 40, SEEK_SET); /* data chunk size */
	n[0] = (unsigned char)(s_wav_bytes);
	n[1] = (unsigned char)(s_wav_bytes >> 8);
	n[2] = (unsigned char)(s_wav_bytes >> 16);
	n[3] = (unsigned char)(s_wav_bytes >> 24);
	fwrite(n, 1, 4, s_wav);
	fclose(s_wav);
	s_wav = NULL;
}

static void dump_ppm(const char* prefix, int index) {
	char path[512];
	unsigned char* row;
	FILE* f;
	int y, x;

	sprintf(path, "%s_%06d.ppm", prefix, index);
	f = fopen(path, "wb");
	if (!f) {
		fprintf(stderr, "cannot write %s\n", path);
		return;
	}
	fprintf(f, "P6\n%d %d\n255\n", SNES_SCREEN_W, SNES_SCREEN_H);
	row = (unsigned char*)malloc((size_t)SNES_SCREEN_W * 3);
	if (!row) {
		fclose(f);
		return;
	}
	for (y = 0; y < SNES_SCREEN_H; y++) {
		const uint16_t* src = s_fb + y * SNES_SCREEN_W;

		for (x = 0; x < SNES_SCREEN_W; x++) {
			uint16_t p = src[x];

			row[x * 3 + 0] = (unsigned char)((p & 0x1F) << 3);
			row[x * 3 + 1] = (unsigned char)(((p >> 5) & 0x1F) << 3);
			row[x * 3 + 2] = (unsigned char)(((p >> 10) & 0x1F) << 3);
		}
		fwrite(row, 1, (size_t)SNES_SCREEN_W * 3, f);
	}
	free(row);
	fclose(f);
	printf("wrote %s\n", path);
}

static uint8_t* read_file(const char* path, uint32_t* size) {
	FILE* f = fopen(path, "rb");
	uint8_t* data;
	long len;

	if (!f) {
		fprintf(stderr, "cannot open %s\n", path);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (len <= 0) {
		fclose(f);
		return NULL;
	}
	data = (uint8_t*)malloc((size_t)len);
	if (!data) {
		fclose(f);
		return NULL;
	}
	if (fread(data, 1, (size_t)len, f) != (size_t)len) {
		free(data);
		fclose(f);
		return NULL;
	}
	fclose(f);
	*size = (uint32_t)len;
	return data;
}

int main(int argc, char** argv) {
	const char* rom_path = NULL;
	const char* prefix = "frame";
	const char* wav_path = NULL;
	int frames = 240;
	int dump_every = 60;
	int i, f;
	uint32_t rom_size = 0;
	uint8_t* rom;
	const char* err;
	uint32_t total_pairs = 0;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-n") && i + 1 < argc) {
			frames = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-d") && i + 1 < argc) {
			dump_every = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-o") && i + 1 < argc) {
			prefix = argv[++i];
		} else if (!strcmp(argv[i], "-w") && i + 1 < argc) {
			wav_path = argv[++i];
		} else if (!strcmp(argv[i], "-i") && i + 1 < argc) {
			int fr = 0, dur = 1;
			unsigned int mask = 0;

			if ((sscanf(argv[++i], "%d:%x:%d", &fr, &mask, &dur) >= 2) && (s_pad_event_count < MAX_PAD_EVENTS)) {
				s_pad_events[s_pad_event_count].frame = fr;
				s_pad_events[s_pad_event_count].mask = (uint16_t)mask;
				s_pad_events[s_pad_event_count].duration = (dur > 0) ? dur : 1;
				s_pad_event_count++;
			}
		} else if (!strcmp(argv[i], "-v")) {
			s_verbose = 1;
		} else if (!strcmp(argv[i], "-m") && i + 1 < argc) {
			unsigned int addr = 0, len = 64;
			int fr = -1;

			if (sscanf(argv[++i], "%x:%u@%d", &addr, &len, &fr) >= 1) {
				s_dump_addr = (int)addr;
				s_dump_len = len;
				s_dump_frame = fr;
			}
#ifdef SNES_BUS_TRACE
		} else if (!strcmp(argv[i], "-wr") && i + 1 < argc) {
			unsigned int addr = 0, len = 64;
			int fr = -1;

			if (sscanf(argv[++i], "%x:%u@%d", &addr, &len, &fr) >= 3) {
				s_wr_base = addr;
				s_wr_len = len;
				s_wr_frame = fr;
			}
#endif
#ifdef SNES_CPU_TRACE
		} else if (!strcmp(argv[i], "-t") && i + 1 < argc) {
			unsigned long start = 0;

			if (sscanf(argv[++i], "%lu:%lu", &start, &s_trace_count) >= 1) {
				s_trace_start = (int)start;
				if (s_trace_count == 0) {
					s_trace_count = 400;
				}
			}
#endif
		} else if (argv[i][0] == '-') {
			fprintf(stderr, "unknown option %s\n", argv[i]);
			return 2;
		} else {
			rom_path = argv[i];
		}
	}

	if (!rom_path) {
		fprintf(stderr, "usage: snestest <rom> [-n frames] [-d every] [-o prefix] [-w out.wav] [-v]\n");
		return 2;
	}

	rom = read_file(rom_path, &rom_size);
	if (!rom) {
		return 1;
	}

	err = snes_load_rom(rom, rom_size);
	if (err) {
		fprintf(stderr, "load error: %s\n", err);
		free(rom);
		return 1;
	}
	printf("loaded %s: %u bytes, %s, sram %u bytes\n", rom_path, g_snes.rom_size, g_snes.lorom ? "LoROM" : "HiROM", g_snes.sram_size);

	if (wav_path) {
		wav_open(wav_path);
	}

	for (f = 0; f < frames; f++) {
#ifdef SNES_BUS_TRACE
		s_cur_frame = f;
#endif
#ifdef SNES_CPU_TRACE
		if ((s_trace_start >= 0) && (f == s_trace_start)) {
			g_snes_trace_on = 1;
		}
#endif
		snes_set_pad(pad_state_for_frame(f));
		snes_run_frame(s_fb, SNES_SCREEN_W);

		if (s_verbose) {
			print_state(f);
			fflush(stdout);
		}
		if ((s_dump_frame >= 0) && (f == s_dump_frame)) {
			dump_mem(f);
		}

		if (dump_every > 0 && (f % dump_every) == 0) {
			dump_ppm(prefix, f);
		}

		if (s_wav) {
			uint32_t n = snes_sound_generate(s_audio, 8192);

			if (n) {
				fwrite(s_audio, 4, n, s_wav);
				s_wav_bytes += n * 4;
				total_pairs += n;
			}
		}
	}

	wav_close();
	printf("ran %d frames, %u audio pairs\n", frames, total_pairs);

	free(rom);
	return 0;
}
