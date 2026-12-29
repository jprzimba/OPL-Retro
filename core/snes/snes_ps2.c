#include "include/opl.h"
#include "include/renderman.h"
#include "include/pad.h"
#include "include/util.h"
#include "include/debug.h"
#include "include/lang.h"
#include "include/ioman.h"
#include "include/themes.h"
#include "include/fntsys.h"
#include <time.h>
#include <audsrv.h>

#include "include/sound.h"
#include "snes.h"
#include "snes_machine.h"
#include "snes_font5x7.h"

#include <archive.h>
#include <archive_entry.h>

#if defined(__GNUC__)
	#define SNES_PS2_NOINLINE __attribute__((noinline, noclone))
#else
	#define SNES_PS2_NOINLINE
#endif

#define SNES_FB_TEX_WIDTH SNES_SCREEN_W
#define SNES_FB_TEX_HEIGHT SNES_SCREEN_H
#define SNES_AUDIO_SAMPLE_RATE 48000
/* snes_sound_generate() returns the exact pair count for the frame (798/799
 * at 60.0988 Hz) accumulated internally, so sound stays locked to the
 * emulated frame clock instead of using wall-clock time (which feeds
 * slowdown back into more audio work and makes performance collapse). */
#define SNES_AUDIO_MAX_SAMPLES 1024
/* Playback-side output buffer: when the emulator runs below 60.0988 Hz the
 * frame takes longer than its 798/799 emulated audio pairs cover, so audsrv
 * would starve between frames.  The output stage linearly stretches the
 * frame's pairs to match real elapsed time (keeping audio continuous and in
 * sync with the slowed video/game) into this buffer. */
#define SNES_AUDIO_OUT_MAX_SAMPLES 2048
#define SNES_AUDIO_CYCLES_PER_MS 294912ull

static uint16_t snes_framebuffer[SNES_FB_TEX_WIDTH * SNES_FB_TEX_HEIGHT] __attribute__((aligned(64)));
static int16_t snes_audio_buffer[SNES_AUDIO_MAX_SAMPLES * 2] __attribute__((aligned(64)));
static int16_t snes_audio_out[SNES_AUDIO_OUT_MAX_SAMPLES * 2] __attribute__((aligned(64)));
static char snes_last_error[256];

const char* snes_get_error(void) {
	return snes_last_error;
}

#define SNES_ARCHIVE_IO_BUFFER_SIZE 16384

typedef struct
{
	int fd;
	la_int64_t size;
	unsigned char buffer[SNES_ARCHIVE_IO_BUFFER_SIZE];
} snes_archive_io_t;

static snes_archive_io_t snes_archive_io;

static int snes_ci_matches(const char* text, size_t length, const char* literal) {
	size_t literalLength = strlen(literal);

	if (length != literalLength) {
		return 0;
	}

	for (size_t i = 0; i < length; i++) {
		char a = text[i];
		char b = literal[i];

		if ((a >= 'A') && (a <= 'Z')) {
			a = (char)(a - 'A' + 'a');
		}
		if ((b >= 'A') && (b <= 'Z')) {
			b = (char)(b - 'A' + 'a');
		}
		if (a != b) {
			return 0;
		}
	}

	return 1;
}

static int snes_path_ends_with_ci(const char* path, const char* suffix) {
	size_t pathLength = strlen(path);
	size_t suffixLength = strlen(suffix);

	if (pathLength <= suffixLength) {
		return 0;
	}
	return snes_ci_matches(path + pathLength - suffixLength, suffixLength, suffix);
}

static int snes_is_archive_path(const char* path) {
	return snes_path_ends_with_ci(path, ".zip") || snes_path_ends_with_ci(path, ".rar") || snes_path_ends_with_ci(path, ".7z");
}

static const char* snes_path_basename(const char* path) {
	const char* base = path;

	for (const char* p = path; *p != '\0'; p++) {
		if ((*p == '/') || (*p == '\\')) {
			base = p + 1;
		}
	}

	return base;
}

static int snes_archive_path_has_junk_component(const char* path) {
	const char* p = path;

	while (*p != '\0') {
		const char* start;

		while ((*p == '/') || (*p == '\\')) {
			p++;
		}
		start = p;
		while ((*p != '\0') && (*p != '/') && (*p != '\\')) {
			p++;
		}
		if ((p > start) && snes_ci_matches(start, (size_t)(p - start), "__MACOSX")) {
			return 1;
		}
	}

	return 0;
}

static int snes_archive_entry_is_rom(struct archive_entry* entry) {
	const char* path = archive_entry_pathname(entry);
	const char* base;
	const char* dot;
	size_t length;
	unsigned int type;

	if ((path == NULL) || (path[0] == '\0')) {
		return 0;
	}

	length = strlen(path);
	if ((path[length - 1] == '/') || (path[length - 1] == '\\')) {
		return 0;
	}

	type = (unsigned int)archive_entry_filetype(entry);
	if (type == (unsigned int)AE_IFDIR) {
		return 0;
	}
	if ((type != 0) && (type != (unsigned int)AE_IFREG)) {
		return 0;
	}

	if (snes_archive_path_has_junk_component(path)) {
		return 0;
	}

	base = snes_path_basename(path);
	if ((base[0] == '\0') || (base[0] == '.')) {
		return 0;
	}

	dot = strrchr(base, '.');
	if ((dot == NULL) || (dot == base)) {
		return 0;
	}

	length = strlen(dot);
	return snes_ci_matches(dot, length, ".sfc") || snes_ci_matches(dot, length, ".smc") || snes_ci_matches(dot, length, ".fig") || snes_ci_matches(dot, length, ".swc");
}

static la_ssize_t snes_archive_read_cb(struct archive* a, void* client_data, const void** buffer) {
	snes_archive_io_t* io = (snes_archive_io_t*)client_data;
	ssize_t length;

	length = read(io->fd, io->buffer, sizeof(io->buffer));
	if (length < 0) {
		archive_set_error(a, errno, "Failed to read archive");
		return -1;
	}

	*buffer = io->buffer;
	return (la_ssize_t)length;
}

static la_int64_t snes_archive_skip_cb(struct archive* a, void* client_data, la_int64_t request) {
	snes_archive_io_t* io = (snes_archive_io_t*)client_data;
	off_t current;
	off_t target;

	(void)a;

	if (request <= 0) {
		return 0;
	}

	current = lseek(io->fd, 0, SEEK_CUR);
	if ((current < 0) || (current >= io->size)) {
		return 0;
	}

	if (request > (io->size - (la_int64_t)current)) {
		target = (off_t)io->size;
	} else {
		target = (off_t)(current + request);
	}

	if (lseek(io->fd, target, SEEK_SET) < 0) {
		return 0;
	}

	return (la_int64_t)(target - current);
}

static la_int64_t snes_archive_seek_cb(struct archive* a, void* client_data, la_int64_t offset, int whence) {
	snes_archive_io_t* io = (snes_archive_io_t*)client_data;
	off_t position;

	position = lseek(io->fd, (off_t)offset, whence);
	if (position < 0) {
		archive_set_error(a, errno, "Failed to seek in archive");
		return ARCHIVE_FATAL;
	}

	return (la_int64_t)position;
}

static int snes_archive_close_cb(struct archive* a, void* client_data) {
	snes_archive_io_t* io = (snes_archive_io_t*)client_data;

	(void)a;

	if (io->fd >= 0) {
		close(io->fd);
		io->fd = -1;
	}

	return ARCHIVE_OK;
}

static void snes_archive_release(struct archive* a, snes_archive_io_t* io) {
	if (a != NULL) {
		archive_read_free(a);
	}

	if (io->fd >= 0) {
		close(io->fd);
		io->fd = -1;
	}
}

static struct archive* snes_archive_open(const char* path, snes_archive_io_t* io) {
	struct archive* a;
	const char* error;

	io->fd = open(path, O_RDONLY);
	if (io->fd < 0) {
		snprintf(snes_last_error, sizeof(snes_last_error), "Cannot open archive: %s", path);
		return NULL;
	}

	io->size = lseek(io->fd, 0, SEEK_END);
	if (io->size < 0) {
		close(io->fd);
		io->fd = -1;
		snprintf(snes_last_error, sizeof(snes_last_error), "Cannot determine archive size: %s", path);
		return NULL;
	}
	lseek(io->fd, 0, SEEK_SET);

	a = archive_read_new();
	if (a == NULL) {
		close(io->fd);
		io->fd = -1;
		snprintf(snes_last_error, sizeof(snes_last_error), "Not enough memory to open archive: %s", path);
		return NULL;
	}

	archive_read_support_filter_none(a);
	archive_read_support_format_zip(a);
	archive_read_support_format_rar(a);
	archive_read_support_format_rar5(a);
	archive_read_support_format_7zip(a);
	archive_read_set_callback_data(a, io);
	archive_read_set_read_callback(a, snes_archive_read_cb);
	archive_read_set_skip_callback(a, snes_archive_skip_cb);
	archive_read_set_seek_callback(a, snes_archive_seek_cb);
	archive_read_set_close_callback(a, snes_archive_close_cb);

	if (archive_read_open1(a) != ARCHIVE_OK) {
		error = archive_error_string(a);
		snprintf(snes_last_error, sizeof(snes_last_error), "Cannot read archive: %s (%s)", path, (error != NULL) ? error : "invalid or unsupported archive");
		snes_archive_release(a, io);
		return NULL;
	}

	return a;
}

static int snes_archive_find_rom(const char* path, int* entry_index, int* size_known, long long* rom_size) {
	struct archive* a;
	struct archive_entry* entry;
	snes_archive_io_t* io = &snes_archive_io;
	int result;
	int index = 0;
	int best_index = -1;
	int best_known = 0;
	long long best_size = 0;
	int saw_oversize = 0;
	long long oversize_size = 0;

	a = snes_archive_open(path, io);
	if (a == NULL) {
		return -1;
	}

	while (1) {
		const char* error;

		result = archive_read_next_header(a, &entry);
		if (result == ARCHIVE_EOF) {
			break;
		}
		if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
			error = archive_error_string(a);
			snprintf(snes_last_error, sizeof(snes_last_error), "Failed to read archive: %s (%s)", path, (error != NULL) ? error : "corrupt or unsupported archive");
			snes_archive_release(a, io);
			return -2;
		}

		if (snes_archive_entry_is_rom(entry)) {
			int known = archive_entry_size_is_set(entry) ? 1 : 0;
			long long size = known ? (long long)archive_entry_size(entry) : 0;

			if (known && (size <= 0)) {
				index++;
				continue;
			}

			if (known && (size > SNES_MAX_ROM_SIZE)) {
				saw_oversize = 1;
				if (size > oversize_size) {
					oversize_size = size;
				}
			} else if ((best_index < 0) || (!best_known && known) || (known && best_known && (size > best_size))) {
				best_index = index;
				best_known = known;
				best_size = size;
			}
		}

		index++;
	}

	snes_archive_release(a, io);

	if (best_index < 0) {
		if (saw_oversize) {
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM too large: %lld bytes (max %d)", oversize_size, SNES_MAX_ROM_SIZE);
		} else {
			snprintf(snes_last_error, sizeof(snes_last_error), "No Mega Drive ROM found in archive: %s", path);
		}
		return -1;
	}

	*entry_index = best_index;
	*size_known = best_known;
	*rom_size = best_size;
	return 0;
}

static int snes_archive_extract_entry(const char* path, int target_index, uint8_t** out_rom, int* out_size) {
	struct archive* a;
	struct archive_entry* entry;
	snes_archive_io_t* io = &snes_archive_io;
	const char* error;
	uint8_t* rom = NULL;
	size_t total = 0;
	int result;
	int index = 0;
	int known;
	long long entry_size;

	a = snes_archive_open(path, io);
	if (a == NULL) {
		return -1;
	}

	while (1) {
		result = archive_read_next_header(a, &entry);
		if (result == ARCHIVE_EOF) {
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM entry not found in archive: %s", path);
			snes_archive_release(a, io);
			return -2;
		}
		if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
			error = archive_error_string(a);
			snprintf(snes_last_error, sizeof(snes_last_error), "Failed to read archive: %s (%s)", path, (error != NULL) ? error : "corrupt or unsupported archive");
			snes_archive_release(a, io);
			return -2;
		}
		if (index == target_index) {
			break;
		}
		index++;
	}

	LOG("SNES: Reading archive entry '%s'\n", archive_entry_pathname(entry));

	known = archive_entry_size_is_set(entry) ? 1 : 0;
	entry_size = known ? (long long)archive_entry_size(entry) : 0;

	if (known) {
		if (entry_size <= 0) {
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM entry is empty in archive: %s", path);
			snes_archive_release(a, io);
			return -2;
		}
		if (entry_size > SNES_MAX_ROM_SIZE) {
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM too large: %lld bytes (max %d)", entry_size, SNES_MAX_ROM_SIZE);
			snes_archive_release(a, io);
			return -2;
		}

		rom = (uint8_t*)malloc((size_t)entry_size);
		if (rom == NULL) {
			snprintf(snes_last_error, sizeof(snes_last_error), "Not enough memory to load ROM (%lld bytes)", entry_size);
			snes_archive_release(a, io);
			return -3;
		}

		while (total < (size_t)entry_size) {
			la_ssize_t length = archive_read_data(a, rom + total, (size_t)entry_size - total);

			if (length < 0) {
				error = archive_error_string(a);
				snprintf(snes_last_error, sizeof(snes_last_error), "Failed to extract ROM from archive: %s (%s)", path, (error != NULL) ? error : "read error");
				free(rom);
				snes_archive_release(a, io);
				return -4;
			}
			if (length == 0) {
				break;
			}
			total += (size_t)length;
		}

		if (total != (size_t)entry_size) {
			snprintf(snes_last_error, sizeof(snes_last_error), "Failed to read ROM from archive (%lld of %lld bytes)", (long long)total, entry_size);
			free(rom);
			snes_archive_release(a, io);
			return -4;
		}
	} else {
		size_t capacity = 64 * 1024;

		rom = (uint8_t*)malloc(capacity);
		if (rom == NULL) {
			snprintf(snes_last_error, sizeof(snes_last_error), "Not enough memory to load ROM (%d bytes)", (int)capacity);
			snes_archive_release(a, io);
			return -3;
		}

		while (1) {
			la_ssize_t length;

			if (total == capacity) {
				if (capacity >= SNES_MAX_ROM_SIZE) {
					uint8_t probe;

					length = archive_read_data(a, &probe, 1);
					if (length < 0) {
						error = archive_error_string(a);
						snprintf(snes_last_error, sizeof(snes_last_error), "Failed to extract ROM from archive: %s (%s)", path, (error != NULL) ? error : "read error");
						free(rom);
						snes_archive_release(a, io);
						return -4;
					}
					if (length > 0) {
						snprintf(snes_last_error, sizeof(snes_last_error), "ROM too large: %lld bytes (max %d)", (long long)total + 1, SNES_MAX_ROM_SIZE);
						free(rom);
						snes_archive_release(a, io);
						return -2;
					}
					break;
				}

				{
					size_t new_capacity = capacity * 2;
					uint8_t* tmp;

					if (new_capacity > SNES_MAX_ROM_SIZE) {
						new_capacity = SNES_MAX_ROM_SIZE;
					}
					tmp = (uint8_t*)realloc(rom, new_capacity);
					if (tmp == NULL) {
						snprintf(snes_last_error, sizeof(snes_last_error), "Not enough memory to load ROM (%d bytes)", (int)new_capacity);
						free(rom);
						snes_archive_release(a, io);
						return -3;
					}
					rom = tmp;
					capacity = new_capacity;
				}
			}

			length = archive_read_data(a, rom + total, capacity - total);
			if (length < 0) {
				error = archive_error_string(a);
				snprintf(snes_last_error, sizeof(snes_last_error), "Failed to extract ROM from archive: %s (%s)", path, (error != NULL) ? error : "read error");
				free(rom);
				snes_archive_release(a, io);
				return -4;
			}
			if (length == 0) {
				break;
			}
			total += (size_t)length;
		}

		if (total == 0) {
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM entry is empty in archive: %s", path);
			free(rom);
			snes_archive_release(a, io);
			return -2;
		}
	}

	snes_archive_release(a, io);
	*out_rom = rom;
	*out_size = (int)total;
	return 0;
}

static int snes_archive_load_rom(const char* path, uint8_t** out_rom, int* out_size) {
	int entry_index = -1;
	int size_known = 0;
	long long rom_size = 0;

	if (snes_archive_find_rom(path, &entry_index, &size_known, &rom_size) != 0) {
		return -1;
	}

	LOG("SNES: Selected archive entry #%d (%s size %lld)\n", entry_index,
	    size_known ? "known" : "unknown", rom_size);
	return snes_archive_extract_entry(path, entry_index, out_rom, out_size);
}

static void snes_update_input(void) {
	uint16_t pad = SNES_PAD_ID;

	if (getKeyPressed(KEY_UP)) {
		pad |= SNES_PAD_UP;
	}
	if (getKeyPressed(KEY_DOWN)) {
		pad |= SNES_PAD_DOWN;
	}
	if (getKeyPressed(KEY_LEFT)) {
		pad |= SNES_PAD_LEFT;
	}
	if (getKeyPressed(KEY_RIGHT)) {
		pad |= SNES_PAD_RIGHT;
	}
	/* SNES face buttons on the PS2 pad: A=Circle B=Cross X=Triangle Y=Square */
	if (getKeyPressed(KEY_CIRCLE)) {
		pad |= SNES_PAD_A;
	}
	if (getKeyPressed(KEY_CROSS)) {
		pad |= SNES_PAD_B;
	}
	if (getKeyPressed(KEY_TRIANGLE)) {
		pad |= SNES_PAD_X;
	}
	if (getKeyPressed(KEY_SQUARE)) {
		pad |= SNES_PAD_Y;
	}
	if (getKeyPressed(KEY_L1)) {
		pad |= SNES_PAD_L;
	}
	if (getKeyPressed(KEY_R1)) {
		pad |= SNES_PAD_R;
	}
	if (getKeyPressed(KEY_START)) {
		pad |= SNES_PAD_START;
	}
	if (getKeyPressed(KEY_SELECT)) {
		pad |= SNES_PAD_SELECT;
	}

	snes_set_pad(pad);
}

static SNES_PS2_NOINLINE void snes_fb_fill(uint16_t* fb, int fb_width, int x0, int y0, int w, int h, uint16_t color) {
	if (w <= 0 || h <= 0) {
		return;
	}
	if (x0 == 0 && (w & 3) == 0 && ((uintptr_t)fb & 7u) == 0 && ((fb_width & 3) == 0)) {
		uint64_t c64 = (uint64_t)color * 0x0001000100010001ull;
		int words = w >> 2;

		for (int y = 0; y < h; y++) {
			uint64_t* dst = (uint64_t*)(fb + (size_t)(y0 + y) * (size_t)fb_width);

			for (int x = 0; x < words; x++) {
				dst[x] = c64;
			}
		}
		return;
	}
	for (int y = 0; y < h; y++) {
		uint16_t* dst = fb + (size_t)(y0 + y) * (size_t)fb_width + (size_t)x0;

		for (int x = 0; x < w; x++) {
			dst[x] = color;
		}
	}
}

static uint8_t snes_font_rows[95][8];
static int snes_font_rows_ready;

static SNES_PS2_NOINLINE void snes_fb_text(uint16_t* fb, int fb_width, int x, int y, int max_x, const char* str, uint16_t color) {
	if (!snes_font_rows_ready) {
		for (int ch = 0; ch < 95; ch++) {
			for (int row = 0; row < 8; row++) {
				unsigned char bits = 0;
				for (int col = 0; col < 5; col++) {
					if (snes_font5x7[ch][col] & (1u << row)) {
						bits |= (unsigned char)(1u << col);
					}
				}
				snes_font_rows[ch][row] = bits;
			}
		}
		snes_font_rows_ready = 1;
	}
	while (*str && (x + 5) <= max_x) {
		unsigned char c = (unsigned char)*str++;

		if ((c < 32) || (c > 126)) {
			c = '?';
		}
		{
			const unsigned char* rows = snes_font_rows[c - 32];

			for (int row = 0; row < 8; row++) {
				unsigned bits = rows[row];
				uint16_t* dst = fb + (size_t)(y + row) * (size_t)fb_width + (size_t)x;

				/* Branchless glyph row: bit set -> fg, clear -> bg (0x8000). */
				dst[0] = (uint16_t)(0x8000u | (uint16_t)(-(int)(bits & 1u)));
				dst[1] = (uint16_t)(0x8000u | (uint16_t)(-(int)((bits >> 1) & 1u)));
				dst[2] = (uint16_t)(0x8000u | (uint16_t)(-(int)((bits >> 2) & 1u)));
				dst[3] = (uint16_t)(0x8000u | (uint16_t)(-(int)((bits >> 3) & 1u)));
				dst[4] = (uint16_t)(0x8000u | (uint16_t)(-(int)((bits >> 4) & 1u)));
			}
		}
		x += 6;
	}
}

/* The SNES core renders 16-bit pixels straight into the texture (no CLUT),
 * so the diagnostics overlay uses fixed colours: solid black bar, white
 * text, which stays readable over any game. */
static SNES_PS2_NOINLINE void snes_pick_overlay_colors(const uint16_t* clut, uint16_t* bg, uint16_t* fg) {
	(void)clut;
	*bg = 0x8000;
	*fg = 0xFFFF;
}

static char* snes_fmt_str(char* p, const char* s) {
	while (*s) {
		*p++ = *s++;
	}
	return p;
}

static char* snes_fmt_dec(char* p, unsigned int v) {
	char tmp[12];
	int n = 0;

	do {
		tmp[n++] = (char)('0' + (v % 10u));
		v /= 10u;
	} while (v);
	while (n) {
		*p++ = tmp[--n];
	}
	return p;
}

static char* snes_fmt_hex(char* p, uint32_t v, int digits) {
	static const char hex[] = "0123456789ABCDEF";

	for (int i = digits - 1; i >= 0; i--) {
		*p++ = hex[(v >> (i * 4)) & 0xFu];
	}
	return p;
}

static char* snes_fmt_ms(char* p, unsigned int tenths) {
	p = snes_fmt_dec(p, tenths / 10u);
	*p++ = '.';
	*p++ = (char)('0' + (tenths % 10u));
	return p;
}

/* EE cycle counter (COP0 register 9) for the per-section timing line of the
 * diagnostics overlay; returns 0 on non-EE builds. */
#if defined(_EE)
static inline uint32_t snes_cycles(void) {
	uint32_t v;

	__asm__ volatile("mfc0 %0, $9" : "=r"(v));
	return v;
}
#else
static inline uint32_t snes_cycles(void) {
	return 0;
}
#endif

static SNES_PS2_NOINLINE void snes_draw_diagnostics(uint16_t* fb, int fb_width, uint16_t bg, uint16_t fg, const char* rom_name, int rom_size, uint32_t frame, int width, int height, int fps_tenths, int emu_tenths, int snd_tenths, int aud_tenths, int draw_tenths, int ppu_tenths, int cpu_tenths, int apu_tenths, int bg_tenths, int cmp_tenths, int obj_tenths, int dsp_tenths, int spc_tenths) {
	char line[96];
	char* p;
	int y = 3;
	const int max_x = (width < fb_width ? width : fb_width) - 2;
	const int line_height = 9;

	snes_fb_fill(fb, fb_width, 0, 0, width, 94, bg);

	snes_fb_text(fb, fb_width, 4, y, max_x, "OPL Retro - Super Nintendo", fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "ROM: ");
	if (rom_name) {
		for (int i = 0; (i < 30) && rom_name[i]; i++) {
			*p++ = rom_name[i];
		}
	}
	p = snes_fmt_str(p, " (");
	p = snes_fmt_dec(p, (unsigned int)rom_size);
	p = snes_fmt_str(p, ") ");
	p = snes_fmt_str(p, g_snes.lorom ? "LoROM" : "HiROM");
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "PC:");
	p = snes_fmt_hex(p, ((uint32_t)g_snes.cpu.pbr << 16) | g_snes.cpu.pc, 6);
	p = snes_fmt_str(p, " P:");
	p = snes_fmt_hex(p, g_snes.cpu.p, 2);
	p = snes_fmt_str(p, " SP:");
	p = snes_fmt_hex(p, g_snes.cpu.s, 4);
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "LINE:");
	p = snes_fmt_dec(p, g_snes.line);
	p = snes_fmt_str(p, " MODE:");
	p = snes_fmt_dec(p, (unsigned int)(g_snes.ppu.bgmode & 7));
	p = snes_fmt_str(p, " DISP:");
	p = snes_fmt_str(p, (g_snes.ppu.inidisp & 0x80) ? "OFF" : "ON");
	p = snes_fmt_str(p, " F:");
	p = snes_fmt_dec(p, frame);
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "IRQ:");
	p = snes_fmt_hex(p, g_snes.nmitimen, 2);
	p = snes_fmt_str(p, " HDMA:");
	p = snes_fmt_hex(p, g_snes.hdma_enable, 2);
	p = snes_fmt_str(p, " FPS:");
	p = snes_fmt_dec(p, (unsigned int)(fps_tenths / 10));
	*p++ = '.';
	p = snes_fmt_dec(p, (unsigned int)(fps_tenths % 10));
	*p++ = ' ';
	p = snes_fmt_str(p, g_snes.cpu.halted ? "STP" : (g_snes.cpu.waiting ? "WAI" : "RUN"));
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "ms EMU:");
	p = snes_fmt_ms(p, (unsigned int)emu_tenths);
	p = snes_fmt_str(p, " SND:");
	p = snes_fmt_ms(p, (unsigned int)snd_tenths);
	p = snes_fmt_str(p, " AUD:");
	p = snes_fmt_ms(p, (unsigned int)aud_tenths);
	p = snes_fmt_str(p, " DRAW:");
	p = snes_fmt_ms(p, (unsigned int)draw_tenths);
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "PPU:");
	p = snes_fmt_ms(p, (unsigned int)ppu_tenths);
	p = snes_fmt_str(p, " bg:");
	p = snes_fmt_ms(p, (unsigned int)bg_tenths);
	p = snes_fmt_str(p, " cmp:");
	p = snes_fmt_ms(p, (unsigned int)cmp_tenths);
	p = snes_fmt_str(p, " obj:");
	p = snes_fmt_ms(p, (unsigned int)obj_tenths);
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = snes_fmt_str(p, "CPU:");
	p = snes_fmt_ms(p, (unsigned int)cpu_tenths);
	p = snes_fmt_str(p, " APU:");
	p = snes_fmt_ms(p, (unsigned int)apu_tenths);
	p = snes_fmt_str(p, " dsp:");
	p = snes_fmt_ms(p, (unsigned int)dsp_tenths);
	p = snes_fmt_str(p, " spc:");
	p = snes_fmt_ms(p, (unsigned int)spc_tenths);
	*p = '\0';
	snes_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	snes_fb_text(fb, fb_width, 4, y, max_x, "R2:diag v12 START+SELECT:exit", fg);
}

/* Playback-stage gain so SNES output sits in the same loudness range as
 * OPL menu audio and TV sources. Kept outside snes_sound_generate() so host WAV
 * regression checks remain bit-identical. The SMW reference peaks around
 * -10 dBFS, so 3x (+9.5 dB) stays below full scale there while making the
 * console output clearly audible; rare peaks are saturated.
 *
 * Linear time-stretch plus gain in one pass for the PS2 playback stage.
 * Endpoints are anchored so consecutive frames join without a phase jump.
 * The pair count comes from a smoothed frame period (never a single missed
 * VSync), so at ~60 Hz this is a ~0.2% stretch and at lower rates it keeps
 * the 48 kHz stream fed instead of dropping audio between frames. */
static SNES_PS2_NOINLINE uint32_t snes_audio_output(const int16_t* in, uint32_t in_pairs, int16_t* out, uint32_t out_pairs) {
	uint32_t j;

	if (in_pairs == 0 || out_pairs == 0) {
		return 0;
	}
	if (in_pairs == 1) {
		int32_t l = (int32_t)in[0] * 3;
		int32_t r = (int32_t)in[1] * 3;

		if (l > 32767) {
			l = 32767;
		} else if (l < -32768) {
			l = -32768;
		}
		if (r > 32767) {
			r = 32767;
		} else if (r < -32768) {
			r = -32768;
		}
		for (j = 0; j < out_pairs; j++) {
			out[j * 2] = (int16_t)l;
			out[j * 2 + 1] = (int16_t)r;
		}
		return out_pairs;
	}
	{
		uint32_t step = (out_pairs == in_pairs) ? 65536u : (uint32_t)(((uint64_t)(in_pairs - 1u) << 16) / (uint64_t)(out_pairs - 1u));
		uint32_t pos = 0;

		for (j = 0; j < out_pairs; j++) {
			int32_t l, r;

			if (out_pairs != in_pairs && j + 1u == out_pairs) {
				l = in[(in_pairs - 1u) * 2];
				r = in[(in_pairs - 1u) * 2 + 1];
			} else if (out_pairs == in_pairs) {
				const int16_t* a = in + j * 2u;

				l = a[0];
				r = a[1];
			} else {
				uint32_t idx = pos >> 16;
				int32_t frac = (int32_t)((pos >> 4) & 0xFFFu);
				const int16_t* a = in + idx * 2u;
				const int16_t* b = a + 2;

				l = a[0] + (((int32_t)b[0] - (int32_t)a[0]) * frac >> 12);
				r = a[1] + (((int32_t)b[1] - (int32_t)a[1]) * frac >> 12);
			}
			l *= 3;
			r *= 3;
			if (l > 32767) {
				l = 32767;
			} else if (l < -32768) {
				l = -32768;
			}
			if (r > 32767) {
				r = 32767;
			} else if (r < -32768) {
				r = -32768;
			}
			out[j * 2] = (int16_t)l;
			out[j * 2 + 1] = (int16_t)r;
			pos += step;
		}
	}
	return out_pairs;
}

int snes_run(const char* rom_path) {
	int fd, size, result = 0;
	uint8_t* rom = NULL;
	GSTEXTURE fbtex;
	const char* rom_name;
	const char* load_error;
	uint32_t frame = 0;
	int diag_visible = 0;
	uint16_t diag_bg = 0x8000;
	uint16_t diag_fg = 0xFFFF;
	int fps_tenths = 0;
	int fps_frames = 0;
	clock_t fps_start = clock();
	int emu_tenths = 0, snd_tenths = 0, aud_tenths = 0, draw_tenths = 0;
	uint64_t prof_emu = 0, prof_snd = 0, prof_aud = 0, prof_draw = 0;
	uint32_t prof_frames = 0;
	int ppu_tenths = 0, cpu_tenths = 0, apu_tenths = 0;
	uint64_t prof_ppu = 0, prof_cpu = 0, prof_apu = 0;
	int bg_tenths = 0, cmp_tenths = 0, obj_tenths = 0, dsp_tenths = 0, spc_tenths = 0;
	uint64_t prof_bg = 0, prof_cmp = 0, prof_obj = 0, prof_dsp = 0;

	snes_last_error[0] = '\0';
	LOG("SNES: Loading ROM '%s'\n", rom_path);
	if (snes_is_archive_path(rom_path)) {
		int archive_result = snes_archive_load_rom(rom_path, &rom, &size);

		if (archive_result < 0) {
			return archive_result;
		}
	} else {
		fd = open(rom_path, O_RDONLY);
		if (fd < 0) {
			snprintf(snes_last_error, sizeof(snes_last_error), "Cannot open ROM: %s", rom_path);
			return -1;
		}

		size = getFileSize(fd);
		if (size <= 0) {
			close(fd);
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM file is empty: %s", rom_path);
			return -2;
		}
		if (size > SNES_MAX_ROM_SIZE) {
			close(fd);
			snprintf(snes_last_error, sizeof(snes_last_error), "ROM too large: %d bytes (max %d)", size, SNES_MAX_ROM_SIZE);
			return -2;
		}

		rom = (uint8_t*)malloc((size_t)size);
		if (rom == NULL) {
			close(fd);
			snprintf(snes_last_error, sizeof(snes_last_error), "Not enough memory to load ROM (%d bytes)", size);
			return -3;
		}

		if (read(fd, rom, size) != size) {
			close(fd);
			free(rom);
			snprintf(snes_last_error, sizeof(snes_last_error), "Failed to read ROM (%d bytes)", size);
			return -4;
		}
		close(fd);
	}

	load_error = snes_load_rom(rom, (uint32_t)size);
	if (load_error != NULL) {
		snprintf(snes_last_error, sizeof(snes_last_error), "%s: %s", load_error, rom_path);
		g_snes.rom = NULL;
		g_snes.rom_size = 0;
		free(rom);
		return -5;
	}
	if (g_snes.cpu.pc < 0x8000) {
		snprintf(snes_last_error, sizeof(snes_last_error), "Invalid reset vector: PC=%04X", g_snes.cpu.pc);
		g_snes.rom = NULL;
		g_snes.rom_size = 0;
		g_snes.rom_mask = 0;
		free(rom);
		return -5;
	}

	rom_name = strrchr(rom_path, '/');
	rom_name = (rom_name != NULL) ? (rom_name + 1) : rom_path;

	snes_pick_overlay_colors(NULL, &diag_bg, &diag_fg);
	memset(snes_framebuffer, 0, sizeof(snes_framebuffer));

	/* The core renders BGR555 with bit 15 set, which is exactly the GS CT16
	 * pixel format, so no CLUT is needed and the frame is drawn straight from
	 * the emulator's framebuffer (Delayed = 1 uploads it when it is drawn). */
	memset(&fbtex, 0, sizeof(fbtex));
	fbtex.Width = SNES_FB_TEX_WIDTH;
	fbtex.Height = SNES_VISIBLE_H;
	fbtex.PSM = GS_PSM_CT16;
	fbtex.TBW = 0;
	fbtex.Mem = (u32*)snes_framebuffer;
	fbtex.Vram = 0;
	fbtex.VramClut = 0;
	fbtex.Filter = GS_FILTER_NEAREST;
	fbtex.Delayed = 1;

	if (isBgmPlaying()) {
		bgmStop();
	}
	audsrv_stop_audio();
	audsrv_adpcm_init();
	{
		struct audsrv_fmt_t fmt;
		int audio_ret;

		fmt.freq = SNES_AUDIO_SAMPLE_RATE;
		fmt.bits = 16;
		fmt.channels = 2;
		audio_ret = audsrv_set_format(&fmt);
		if (audio_ret != 0) {
			LOG("SNES: audsrv_set_format failed: %d (%s)\n", audio_ret, audsrv_get_error_string());
		}
	}
	/* Do not inherit OPL's BGM volume (default 70% = -8.8 dB, or mute). */
	audsrv_set_volume(100);
	{
		/* Start the frame-period tracker from a sane nominal 60 Hz frame;
		 * audio_last_cycle is armed just before the loop so the first frame
		 * never uses the absolute COP0 uptime since console boot. */
		uint32_t audio_last_cycle = snes_cycles();
		uint32_t audio_smooth_q4 = 78643200u; /* 4,915,200 cycles * 16 */
		int audio_clock_ready = 0;

		while (1) {
			int width, height;

			readPads();

			if (getKeyPressed(KEY_START) && getKeyPressed(KEY_SELECT)) {
				break;
			}

			if (getKeyOn(KEY_R2)) {
				diag_visible = !diag_visible;
			}

			snes_update_input();
			{
				uint32_t c0 = snes_cycles();
				uint32_t c1, c2, c3;

				uint32_t p0 = snes_prof_ppu, k0 = snes_prof_cpu, a0 = snes_prof_apu;
				uint32_t b0 = snes_prof_ppu_bg, m0 = snes_prof_ppu_comp, o0 = snes_prof_ppu_obj, d0 = snes_prof_dsp;

				snes_prof_on = diag_visible ? 1u : 0u;
				snes_run_frame(snes_framebuffer, SNES_FB_TEX_WIDTH);
				prof_ppu += (uint64_t)(snes_prof_ppu - p0);
				prof_cpu += (uint64_t)(snes_prof_cpu - k0);
				prof_apu += (uint64_t)(snes_prof_apu - a0);
				prof_bg += (uint64_t)(snes_prof_ppu_bg - b0);
				prof_cmp += (uint64_t)(snes_prof_ppu_comp - m0);
				prof_obj += (uint64_t)(snes_prof_ppu_obj - o0);
				prof_dsp += (uint64_t)(snes_prof_dsp - d0);
				c1 = snes_cycles();
#if defined(SNES_TEST_SILENT_AUDIO) && SNES_TEST_SILENT_AUDIO
				c2 = c1;
				c3 = c1;
#else
				{
					uint32_t samples = snes_sound_generate(snes_audio_buffer, SNES_AUDIO_MAX_SAMPLES);

					if (samples != 0) {
						uint32_t out_pairs = samples;
						int bytes;

	#if defined(_EE)
						{
							uint32_t dt = c1 - audio_last_cycle;

							audio_last_cycle = c1;
							if (!audio_clock_ready) {
								if (dt != 0 && dt < 20000000u) {
									audio_smooth_q4 = dt << 4;
								}
								audio_clock_ready = 1;
							} else if (dt != 0 && dt < 20000000u) {
								int32_t target = (int32_t)(dt << 4);
								int32_t diff = target - (int32_t)audio_smooth_q4;

								/* Slow 1/128 frame-period tracker: removes per-frame
								 * jitter and missed VSync spikes, while still settling
								 * during the silent boot frames. */
								audio_smooth_q4 = (uint32_t)((int32_t)audio_smooth_q4 + (diff >> 7));
							}
							if (audio_clock_ready) {
								uint32_t want = (audio_smooth_q4 + 49152u) / 98304u;
								uint32_t max_want = samples * 2u;

								if (max_want > SNES_AUDIO_OUT_MAX_SAMPLES) {
									max_want = SNES_AUDIO_OUT_MAX_SAMPLES;
								}
								if (want == 0) {
									want = samples;
								} else if (want > max_want) {
									/* Never let audio over-production make
									 * audsrv_wait_audio throttle the emulator. */
									want = max_want;
								}
								out_pairs = want;
							}
						}
	#endif
						snes_audio_output(snes_audio_buffer, samples, snes_audio_out, out_pairs);
						bytes = (int)out_pairs * 4;
						c2 = snes_cycles();
						audsrv_wait_audio(bytes);
						audsrv_play_audio((const char*)snes_audio_out, bytes);
						c3 = snes_cycles();
					} else {
						c2 = c1;
						c3 = c1;
					}
				}
#endif
				prof_emu += (uint64_t)(c1 - c0);
				prof_snd += (uint64_t)(c2 - c1);
				prof_aud += (uint64_t)(c3 - c2);
				prof_frames++;
			}

			frame++;

			fps_frames++;
			{
				clock_t now = clock();
				clock_t elapsed = now - fps_start;
				if ((elapsed > 0) && (elapsed >= (CLOCKS_PER_SEC / 2))) {
					fps_tenths = (int)(((uint64_t)fps_frames * 10u * (uint64_t)CLOCKS_PER_SEC) / (uint64_t)elapsed);
					fps_frames = 0;
					fps_start = now;
				}
			}

			/* 256x224 NTSC image stretched to the full 640x480 screen, the same
			 * aspect ratio the console produces on a 4:3 display. */
			width = SNES_SCREEN_W;
			height = SNES_VISIBLE_H;

			if (diag_visible) {
				snes_draw_diagnostics(snes_framebuffer, SNES_FB_TEX_WIDTH, diag_bg, diag_fg, rom_name, size, frame, width, height, fps_tenths, emu_tenths, snd_tenths, aud_tenths, draw_tenths, ppu_tenths, cpu_tenths, apu_tenths, bg_tenths, cmp_tenths, obj_tenths, dsp_tenths, spc_tenths);
			}

			{
				uint32_t d0 = snes_cycles();
				uint32_t d1;

				rmStartFrameNoClear();
				fbtex.Vram = 0;
				rmDrawPixmapRegion(&fbtex, 0, 0, 640, 480, 0, 0, width, height, gDefaultCol);

				rmEndFrame();
				d1 = snes_cycles();
				prof_draw += (uint64_t)(d1 - d0);
			}

			if (prof_frames >= 60) {
				uint64_t den = (uint64_t)prof_frames * 294912ull; /* EE cycles per ms */

				emu_tenths = (int)((prof_emu * 10ull + den / 2) / den);
				snd_tenths = (int)((prof_snd * 10ull + den / 2) / den);
				aud_tenths = (int)((prof_aud * 10ull + den / 2) / den);
				draw_tenths = (int)((prof_draw * 10ull + den / 2) / den);
				ppu_tenths = (int)((prof_ppu * 10ull + den / 2) / den);
				cpu_tenths = (int)((prof_cpu * 10ull + den / 2) / den);
				apu_tenths = (int)((prof_apu * 10ull + den / 2) / den);
				bg_tenths = (int)((prof_bg * 10ull + den / 2) / den);
				cmp_tenths = (int)((prof_cmp * 10ull + den / 2) / den);
				obj_tenths = (int)((prof_obj * 10ull + den / 2) / den);
				dsp_tenths = (int)((prof_dsp * 10ull + den / 2) / den);
				spc_tenths = apu_tenths - dsp_tenths;
				if (spc_tenths < 0) {
					spc_tenths = 0;
				}
				prof_emu = prof_snd = prof_aud = prof_draw = 0;
				prof_ppu = prof_cpu = prof_apu = 0;
				prof_bg = prof_cmp = prof_obj = prof_dsp = 0;
				prof_frames = 0;
			}
		}
	}

	audsrv_stop_audio();
	audioSetVolume();
	sfxInit(0);
	if (gEnableBGM) {
		bgmStart();
	}

	g_snes.rom = NULL;
	g_snes.rom_size = 0;
	g_snes.rom_mask = 0;
	free(rom);

	LOG("SNES: Exiting ROM\n");
	return result;
}
