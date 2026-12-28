#include "include/opl.h"
#include "include/renderman.h"
#include "include/pad.h"
#include "include/util.h"
#include "include/debug.h"
#include "include/lang.h"
#include "include/ioman.h"
#include "include/themes.h"
#include "include/fntsys.h"
#include "include/sound.h"
#include "mame.h"
#include "cps1.h"
#include "mame_font5x7.h"

#include <time.h>
#include <sys/stat.h>
#include <audsrv.h>
#include <archive.h>
#include <archive_entry.h>

#define MAME_FB_TEX_WIDTH CPS1_SCREEN_WIDTH
#define MAME_FB_TEX_HEIGHT CPS1_SCREEN_HEIGHT
#define MAME_ARCHIVE_IO_BUFFER_SIZE 16384
#define MAME_ARCHIVE_ENTRY_MAX 0x80000
#define MAME_AUDIO_SAMPLE_RATE 48000
#define MAME_AUDIO_MAX_SAMPLES 1024

typedef struct
{
	int fd;
	la_int64_t size;
	unsigned char buffer[MAME_ARCHIVE_IO_BUFFER_SIZE];
} mame_archive_io_t;

static mame_archive_io_t mame_archive_io;
static uint16_t mame_framebuffer[MAME_FB_TEX_WIDTH * MAME_FB_TEX_HEIGHT] __attribute__((aligned(64)));
static int16_t mame_audio_buffer[MAME_AUDIO_MAX_SAMPLES * 2] __attribute__((aligned(64)));
static char mame_last_error[256];

const char* mame_get_error(void) {
	return mame_last_error;
}

static int mame_path_ends_with_ci(const char* path, const char* suffix) {
	size_t pathLength = strlen(path);
	size_t suffixLength = strlen(suffix);

	if (pathLength <= suffixLength) {
		return 0;
	}
	for (size_t i = 0; i < suffixLength; i++) {
		char a = path[pathLength - suffixLength + i];
		char b = suffix[i];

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

static int mame_is_archive_path(const char* path) {
	return mame_path_ends_with_ci(path, ".zip") || mame_path_ends_with_ci(path, ".rar") || mame_path_ends_with_ci(path, ".7z");
}

static la_ssize_t mame_archive_read_cb(struct archive* a, void* client_data, const void** buffer) {
	mame_archive_io_t* io = (mame_archive_io_t*)client_data;
	ssize_t length = read(io->fd, io->buffer, sizeof(io->buffer));

	if (length < 0) {
		archive_set_error(a, errno, "Failed to read archive");
		return -1;
	}
	*buffer = io->buffer;
	return (la_ssize_t)length;
}

static la_int64_t mame_archive_skip_cb(struct archive* a, void* client_data, la_int64_t request) {
	mame_archive_io_t* io = (mame_archive_io_t*)client_data;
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

static la_int64_t mame_archive_seek_cb(struct archive* a, void* client_data, la_int64_t offset, int whence) {
	mame_archive_io_t* io = (mame_archive_io_t*)client_data;
	off_t position = lseek(io->fd, (off_t)offset, whence);

	if (position < 0) {
		archive_set_error(a, errno, "Failed to seek in archive");
		return ARCHIVE_FATAL;
	}
	return (la_int64_t)position;
}

static int mame_archive_close_cb(struct archive* a, void* client_data) {
	mame_archive_io_t* io = (mame_archive_io_t*)client_data;

	(void)a;
	if (io->fd >= 0) {
		close(io->fd);
		io->fd = -1;
	}
	return ARCHIVE_OK;
}

static void mame_archive_release(struct archive* a, mame_archive_io_t* io) {
	if (a != NULL) {
		archive_read_free(a);
	}
	if (io->fd >= 0) {
		close(io->fd);
		io->fd = -1;
	}
}

static struct archive* mame_archive_open(const char* path, mame_archive_io_t* io) {
	struct archive* a;
	const char* error;

	io->fd = open(path, O_RDONLY);
	if (io->fd < 0) {
		snprintf(mame_last_error, sizeof(mame_last_error), "Cannot open archive: %s", path);
		return NULL;
	}
	io->size = lseek(io->fd, 0, SEEK_END);
	if (io->size < 0) {
		close(io->fd);
		io->fd = -1;
		snprintf(mame_last_error, sizeof(mame_last_error), "Cannot determine archive size: %s", path);
		return NULL;
	}
	lseek(io->fd, 0, SEEK_SET);

	a = archive_read_new();
	if (a == NULL) {
		close(io->fd);
		io->fd = -1;
		snprintf(mame_last_error, sizeof(mame_last_error), "Not enough memory to open archive: %s", path);
		return NULL;
	}
	archive_read_support_filter_none(a);
	archive_read_support_format_zip(a);
	archive_read_support_format_rar(a);
	archive_read_support_format_rar5(a);
	archive_read_support_format_7zip(a);
	archive_read_set_callback_data(a, io);
	archive_read_set_read_callback(a, mame_archive_read_cb);
	archive_read_set_skip_callback(a, mame_archive_skip_cb);
	archive_read_set_seek_callback(a, mame_archive_seek_cb);
	archive_read_set_close_callback(a, mame_archive_close_cb);

	if (archive_read_open1(a) != ARCHIVE_OK) {
		error = archive_error_string(a);
		snprintf(mame_last_error, sizeof(mame_last_error), "Cannot read archive: %s (%s)", path, (error != NULL) ? error : "invalid or unsupported archive");
		mame_archive_release(a, io);
		return NULL;
	}
	return a;
}

static int mame_archive_entry_has_stem(const char* entry_name, const char* stem) {
	const char* base = entry_name;
	const char* p;
	size_t i;

	if (entry_name == NULL) {
		return 0;
	}
	for (p = entry_name; *p != '\0'; p++) {
		if ((*p == '/') || (*p == '\\')) {
			base = p + 1;
		}
	}
	for (i = 0; stem[i] != '\0'; i++) {
		char c = base[i];

		if (c == '\0') {
			return 0;
		}
		if ((c >= 'A') && (c <= 'Z')) {
			c = (char)(c - 'A' + 'a');
		}
		if (c != stem[i]) {
			return 0;
		}
	}
	return (base[i] == '\0') || (base[i] == '.');
}

const char* mame_get_archive_title(const char* archive_path) {
	struct archive* a;
	struct archive_entry* entry;
	mame_archive_io_t* io = &mame_archive_io;
	unsigned int seen = 0;
	int result;

	if (archive_path == NULL) {
		return NULL;
	}
	a = mame_archive_open(archive_path, io);
	if (a == NULL) {
		return NULL;
	}
	while (1) {
		result = archive_read_next_header(a, &entry);
		if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
			break;
		}
		if (archive_entry_filetype(entry) == AE_IFDIR) {
			continue;
		}
		{
			const char* name = archive_entry_pathname(entry);

			if (mame_archive_entry_has_stem(name, "cde_21a")) {
				seen |= 1u << 0;
			} else if (mame_archive_entry_has_stem(name, "cde_22a")) {
				seen |= 1u << 1;
			} else if (mame_archive_entry_has_stem(name, "cde_23a")) {
				seen |= 1u << 2;
			} else if (mame_archive_entry_has_stem(name, "cdu_21a")) {
				seen |= 1u << 3;
			} else if (mame_archive_entry_has_stem(name, "cdu_22a")) {
				seen |= 1u << 4;
			} else if (mame_archive_entry_has_stem(name, "cdu_23a")) {
				seen |= 1u << 5;
			} else if (mame_archive_entry_has_stem(name, "cdt_21")) {
				seen |= 1u << 6;
			} else if (mame_archive_entry_has_stem(name, "cdt_22")) {
				seen |= 1u << 7;
			} else if (mame_archive_entry_has_stem(name, "cdt_23")) {
				seen |= 1u << 8;
			} else if (mame_archive_entry_has_stem(name, "cdj_21a")) {
				seen |= 1u << 9;
			} else if (mame_archive_entry_has_stem(name, "cdj_22a")) {
				seen |= 1u << 10;
			} else if (mame_archive_entry_has_stem(name, "cdj_23a")) {
				seen |= 1u << 11;
			}
		}
		if ((seen & 0x007u) == 0x007u) {
			mame_archive_release(a, io);
			return mame_get_game_title("dino");
		}
		if ((seen & 0x038u) == 0x038u) {
			mame_archive_release(a, io);
			return mame_get_game_title("dinou");
		}
		if ((seen & 0x1C0u) == 0x1C0u) {
			mame_archive_release(a, io);
			return mame_get_game_title("dinoa");
		}
		if ((seen & 0xE00u) == 0xE00u) {
			mame_archive_release(a, io);
			return mame_get_game_title("dinoj");
		}
	}
	mame_archive_release(a, io);
	return NULL;
}

static int mame_load_romset(const char* path) {
	struct archive* a;
	struct archive_entry* entry;
	mame_archive_io_t* io = &mame_archive_io;
	uint8_t* buffer;
	int matched = 0;

	a = mame_archive_open(path, io);
	if (a == NULL) {
		return -1;
	}
	buffer = (uint8_t*)malloc(MAME_ARCHIVE_ENTRY_MAX);
	if (buffer == NULL) {
		snprintf(mame_last_error, sizeof(mame_last_error), "Not enough memory to load ROM archive");
		mame_archive_release(a, io);
		return -2;
	}

	while (1) {
		int result = archive_read_next_header(a, &entry);
		la_int64_t size;
		size_t total = 0;

		if (result == ARCHIVE_EOF) {
			break;
		}
		if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
			const char* error = archive_error_string(a);

			snprintf(mame_last_error, sizeof(mame_last_error), "Failed to read archive: %s (%s)", path, (error != NULL) ? error : "corrupt or unsupported archive");
			free(buffer);
			mame_archive_release(a, io);
			return -3;
		}
		if ((archive_entry_filetype(entry) == AE_IFDIR) || !archive_entry_size_is_set(entry)) {
			continue;
		}
		size = (la_int64_t)archive_entry_size(entry);
		if ((size <= 0) || (size > MAME_ARCHIVE_ENTRY_MAX)) {
			continue;
		}
		while (total < (size_t)size) {
			la_ssize_t length = archive_read_data(a, buffer + total, (size_t)size - total);

			if (length < 0) {
				const char* error = archive_error_string(a);

				snprintf(mame_last_error, sizeof(mame_last_error), "Failed to extract archive: %s (%s)", path, (error != NULL) ? error : "corrupt entry");
				free(buffer);
				mame_archive_release(a, io);
				return -4;
			}
			if (length == 0) {
				break;
			}
			total += (size_t)length;
		}
		if (total == (size_t)size) {
			int add_result = cps1_romset_add(buffer, (uint32_t)size);

			if (add_result < 0) {
				snprintf(mame_last_error, sizeof(mame_last_error), "Unsupported CPS1 ROM entry in: %s", path);
				free(buffer);
				mame_archive_release(a, io);
				return -5;
			}
			matched += add_result;
		}
	}

	free(buffer);
	mame_archive_release(a, io);

	if (cps1_romset_finish() != 0) {
		snprintf(mame_last_error, sizeof(mame_last_error), "Incomplete CPS1 ROM set for Cadillacs and Dinosaurs (found %08X, required %08X)", (unsigned int)cps1_romset_found_mask(), (unsigned int)cps1_romset_required_mask());
		return -6;
	}
	LOG("MAME: Loaded %d CPS1 ROM entries from %s\n", matched, path);
	return 0;
}

static uint8_t mame_font_rows[95][8];
static int mame_font_rows_ready;

static void mame_fb_text(uint16_t* fb, int fb_width, int x, int y, int max_x, const char* str, uint16_t color) {
	if (!mame_font_rows_ready) {
		for (int ch = 0; ch < 95; ch++) {
			for (int row = 0; row < 8; row++) {
				unsigned char bits = 0;

				for (int col = 0; col < 5; col++) {
					if (mame_font5x7[ch * 5 + col] & (1u << row)) {
						bits |= (unsigned char)(1u << col);
					}
				}
				mame_font_rows[ch][row] = bits;
			}
		}
		mame_font_rows_ready = 1;
	}
	while (*str && (x + 5) <= max_x) {
		unsigned char c = (unsigned char)*str++;

		if ((c < 32) || (c > 126)) {
			c = '?';
		}
		{
			const unsigned char* rows = mame_font_rows[c - 32];

			for (int row = 0; row < 8; row++) {
				unsigned char bits = rows[row];

				if (bits) {
					uint16_t* dst = fb + (size_t)(y + row) * (size_t)fb_width + (size_t)x;

					if (bits & 1u) {
						dst[0] = color;
					}
					if (bits & 2u) {
						dst[1] = color;
					}
					if (bits & 4u) {
						dst[2] = color;
					}
					if (bits & 8u) {
						dst[3] = color;
					}
					if (bits & 16u) {
						dst[4] = color;
					}
				}
			}
		}
		x += 6;
	}
}

static char* mame_fmt_str(char* p, const char* s) {
	while (*s) {
		*p++ = *s++;
	}
	return p;
}

static char* mame_fmt_dec(char* p, unsigned int v) {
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

static char* mame_fmt_hex(char* p, uint32_t v, int digits) {
	static const char hex[] = "0123456789ABCDEF";

	for (int i = digits - 1; i >= 0; i--) {
		*p++ = hex[(v >> (i * 4)) & 0xFu];
	}
	return p;
}

static void mame_draw_diagnostics(uint16_t* fb, int fb_width, const char* rom_name, int rom_size, uint32_t frame, int fps_tenths) {
	const uint16_t bg = 0x8000;
	const uint16_t fg = 0xFFFF;
	char line[96];
	char* p;
	int y = 3;
	const int max_x = fb_width - 2;
	const int line_height = 9;

	for (int row = 0; row < 66; row++) {
		uint16_t* dst = fb + (size_t)row * (size_t)fb_width;

		for (int x = 0; x < fb_width; x++) {
			dst[x] = bg;
		}
	}

	mame_fb_text(fb, fb_width, 4, y, max_x, "OPL Retro - MAME (CPS1)", fg);
	y += line_height;

	if (g_cps1.cpu.fault) {
		p = line;
		p = mame_fmt_str(p, "FAULT VEC:");
		p = mame_fmt_dec(p, (unsigned int)g_cps1.cpu.fault_vector);
		p = mame_fmt_str(p, " PC:");
		p = mame_fmt_hex(p, g_cps1.cpu.fault_pc, 8);
		p = mame_fmt_str(p, " OP:");
		p = mame_fmt_hex(p, g_cps1.cpu.fault_opcode, 4);
		*p = '\0';
		mame_fb_text(fb, fb_width, 4, y, max_x, line, fg);
		y += line_height;
	}

	p = line;
	p = mame_fmt_str(p, "ROM: ");
	if (rom_name) {
		for (int i = 0; (i < 36) && rom_name[i]; i++) {
			*p++ = rom_name[i];
		}
	}
	p = mame_fmt_str(p, " (");
	p = mame_fmt_dec(p, (unsigned int)rom_size);
	p = mame_fmt_str(p, ")");
	*p = '\0';
	mame_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = mame_fmt_str(p, "CPU PC:");
	p = mame_fmt_hex(p, g_cps1.cpu.pc, 8);
	p = mame_fmt_str(p, " SR:");
	p = mame_fmt_hex(p, g_cps1.cpu.sr, 4);
	p = mame_fmt_str(p, " SP:");
	p = mame_fmt_hex(p, g_cps1.cpu.a[7], 8);
	*p = '\0';
	mame_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = mame_fmt_str(p, "CPS1 L:");
	p = mame_fmt_hex(p, g_cps1.layer_control, 4);
	p = mame_fmt_str(p, " V:");
	p = mame_fmt_hex(p, g_cps1.video_control, 4);
	p = mame_fmt_str(p, " F:");
	p = mame_fmt_dec(p, frame);
	*p = '\0';
	mame_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = mame_fmt_str(p, "FPS:");
	p = mame_fmt_dec(p, (unsigned int)(fps_tenths / 10));
	*p++ = '.';
	p = mame_fmt_dec(p, (unsigned int)(fps_tenths % 10));
	*p++ = ' ';
	p = mame_fmt_str(p, g_cps1.cpu.halted ? "HALT" : (g_cps1.cpu.stopped ? "STOP" : "RUN"));
	*p = '\0';
	mame_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	mame_fb_text(fb, fb_width, 4, y, max_x, "R2:diag START+SELECT:exit", fg);
}

static void mame_update_input(void) {
	uint16_t players = 0xFFFF;
	uint8_t system = 0xFF;
	uint8_t extra = 0xFF;

	if (getKeyPressed(KEY_UP)) {
		players &= (uint16_t) ~(1u << 3);
	}
	if (getKeyPressed(KEY_DOWN)) {
		players &= (uint16_t) ~(1u << 2);
	}
	if (getKeyPressed(KEY_LEFT)) {
		players &= (uint16_t) ~(1u << 1);
	}
	if (getKeyPressed(KEY_RIGHT)) {
		players &= (uint16_t) ~(1u << 0);
	}
	if (getKeyPressed(KEY_SQUARE)) {
		players &= (uint16_t) ~(1u << 4);
	}
	if (getKeyPressed(KEY_CROSS)) {
		players &= (uint16_t) ~(1u << 5);
	}
	if (getKeyPressed(KEY_CIRCLE)) {
		players &= (uint16_t) ~(1u << 6);
	}
	if (getKeyPressed(KEY_TRIANGLE)) {
		extra &= (uint8_t) ~(1u << 0);
	}
	if (getKeyPressed(KEY_L1)) {
		extra &= (uint8_t) ~(1u << 1);
	}
	if (getKeyPressed(KEY_R1)) {
		extra &= (uint8_t) ~(1u << 2);
	}
	if (getKeyPressed(KEY_SELECT)) {
		system &= (uint8_t) ~(1u << 0);
	}
	if (getKeyPressed(KEY_START)) {
		system &= (uint8_t) ~(1u << 4);
	}
	cps1_set_input(system, players, 0xFF, 0xFF, extra);
}

int mame_run(const char* rom_path) {
	GSTEXTURE fbtex;
	int result = 0;
	const char* rom_name;
	int rom_size = 0;
	uint32_t frame = 0;
	int diag_visible = 0;
	int fps_tenths = 0;
	int fps_frames = 0;
	int audio_frac = 0;
	clock_t fps_start = clock();
	struct stat st;

	mame_last_error[0] = '\0';
	LOG("MAME: Loading ROM archive '%s'\n", rom_path);

	if (!mame_is_archive_path(rom_path)) {
		snprintf(mame_last_error, sizeof(mame_last_error), "MAME CPS1 requires a .zip, .rar or .7z ROM archive");
		return -1;
	}
	if (cps1_alloc_roms() != 0) {
		snprintf(mame_last_error, sizeof(mame_last_error), "Not enough memory to load CPS1 ROM set");
		return -2;
	}
	cps1_romset_begin();
	result = mame_load_romset(rom_path);
	if (result != 0) {
		cps1_free_roms();
		return result;
	}

	cps1_reset();
	if ((g_cps1.cpu.pc == 0) || (g_cps1.cpu.pc >= g_cps1.main_rom_size) || ((g_cps1.cpu.pc & 1u) != 0)) {
		snprintf(mame_last_error, sizeof(mame_last_error), "Invalid CPS1 reset vector: PC=%08X SSP=%08X", (unsigned int)g_cps1.cpu.pc, (unsigned int)g_cps1.cpu.a[7]);
		cps1_free_roms();
		return -3;
	}

	if (stat(rom_path, &st) == 0) {
		rom_size = (int)st.st_size;
	}
	rom_name = rom_path;
	for (const char* p = rom_path; *p != '\0'; p++) {
		if ((*p == '/') || (*p == '\\')) {
			rom_name = p + 1;
		}
	}

	memset(mame_framebuffer, 0, sizeof(mame_framebuffer));
	memset(&fbtex, 0, sizeof(fbtex));
	fbtex.Width = MAME_FB_TEX_WIDTH;
	fbtex.Height = MAME_FB_TEX_HEIGHT;
	fbtex.PSM = GS_PSM_CT16;
	fbtex.TBW = 0;
	fbtex.Mem = (u32*)mame_framebuffer;
	fbtex.Clut = NULL;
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

		fmt.freq = MAME_AUDIO_SAMPLE_RATE;
		fmt.bits = 16;
		fmt.channels = 2;
		audio_ret = audsrv_set_format(&fmt);
		if (audio_ret != 0) {
			LOG("MAME: audsrv_set_format failed: %d (%s)\n", audio_ret, audsrv_get_error_string());
		}
	}
	audsrv_set_volume(100);

	while (1) {
		readPads();

		if (getKeyPressed(KEY_START) && getKeyPressed(KEY_SELECT)) {
			break;
		}
		if (getKeyOn(KEY_R2)) {
			diag_visible = !diag_visible;
		}
		mame_update_input();
		cps1_run_frame();
		cps1_render_frame(mame_framebuffer, MAME_FB_TEX_WIDTH);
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
		if (diag_visible || g_cps1.cpu.fault) {
			mame_draw_diagnostics(mame_framebuffer, MAME_FB_TEX_WIDTH, rom_name, rom_size, frame, fps_tenths);
		}
		/* 48000 * 262 * 768 / 12000000 = 804.864 samples per video frame.
		   Keep the exact fractional rate so audio never drifts or blocks the
		   emulator with growing audsrv latency. */
		{
			int samples = 804;
			int bytes;

			audio_frac += 108;
			samples += audio_frac / 125;
			audio_frac %= 125;
			if (samples > MAME_AUDIO_MAX_SAMPLES) {
				samples = MAME_AUDIO_MAX_SAMPLES;
			}
			bytes = samples * 4;
			cps1_qsound_fill_audio(mame_audio_buffer, samples);
			audsrv_wait_audio(bytes);
			audsrv_play_audio((const char*)mame_audio_buffer, bytes);
		}

		rmStartFrameNoClear();
		fbtex.Vram = 0;
		rmDrawPixmapRegion(&fbtex, 0, 0, 640, 480, 0, 0, MAME_FB_TEX_WIDTH, MAME_FB_TEX_HEIGHT, gDefaultCol);
		rmEndFrame();
	}

	audsrv_stop_audio();
	audioSetVolume();
	sfxInit(0);
	if (gEnableBGM) {
		bgmStart();
	}

	cps1_free_roms();
	LOG("MAME: Exiting ROM\n");
	return result;
}
