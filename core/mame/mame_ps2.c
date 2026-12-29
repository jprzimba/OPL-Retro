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
#include <timer.h>
#include <sys/stat.h>
#include <audsrv.h>
#include <archive.h>
#include <archive_entry.h>

#define MAME_FB_TEX_WIDTH CPS1_SCREEN_WIDTH
#define MAME_FB_TEX_HEIGHT CPS1_SCREEN_HEIGHT
#define MAME_ARCHIVE_IO_BUFFER_SIZE 16384
#define MAME_ARCHIVE_ENTRY_MAX 0x80000
#define MAME_AUDIO_SAMPLE_RATE 48000
#define MAME_AUDIO_MAX_SAMPLES 2048
#define MAME_AUDIO_QUEUE_SAMPLES 8192
#define MAME_AUDIO_QUEUE_MASK (MAME_AUDIO_QUEUE_SAMPLES - 1)

typedef struct
{
	int fd;
	la_int64_t size;
	unsigned char buffer[MAME_ARCHIVE_IO_BUFFER_SIZE];
} mame_archive_io_t;

static mame_archive_io_t mame_archive_io;
static uint16_t mame_framebuffer[MAME_FB_TEX_WIDTH * MAME_FB_TEX_HEIGHT] __attribute__((aligned(64)));
static int16_t mame_audio_buffer[MAME_AUDIO_MAX_SAMPLES * 2] __attribute__((aligned(64)));
static int16_t mame_audio_queue[MAME_AUDIO_QUEUE_SAMPLES * 2] __attribute__((aligned(64)));
static char mame_last_error[256];
static uint32_t mame_prof_tenths[7];

static int mame_audio_queue_count;
static int mame_audio_queue_head;
static int mame_audio_queue_tail;

static void mame_audio_queue_reset(void) {
	mame_audio_queue_count = 0;
	mame_audio_queue_head = 0;
	mame_audio_queue_tail = 0;
}

static void mame_audio_queue_push(const int16_t* samples, int frames) {
	while (frames > 0) {
		int space = MAME_AUDIO_QUEUE_SAMPLES - mame_audio_queue_count;
		int chunk;

		if (space <= 0) {
			return;
		}
		chunk = frames;
		if (chunk > space) {
			chunk = space;
		}
		if (chunk > (MAME_AUDIO_QUEUE_SAMPLES - mame_audio_queue_tail)) {
			chunk = MAME_AUDIO_QUEUE_SAMPLES - mame_audio_queue_tail;
		}
		memcpy(mame_audio_queue + (size_t)mame_audio_queue_tail * 2u, samples, (size_t)chunk * 4u);
		mame_audio_queue_tail = (mame_audio_queue_tail + chunk) & MAME_AUDIO_QUEUE_MASK;
		mame_audio_queue_count += chunk;
		samples += (size_t)chunk * 2u;
		frames -= chunk;
	}
}

static int mame_audio_queue_submit(void) {
	int available = audsrv_available();
	int contiguous;
	int frames;
	int bytes;
	int result;

	if ((available <= 0) || (mame_audio_queue_count <= 0)) {
		return 0;
	}
	contiguous = MAME_AUDIO_QUEUE_SAMPLES - mame_audio_queue_head;
	frames = mame_audio_queue_count;
	if (frames > contiguous) {
		frames = contiguous;
	}
	if (frames > MAME_AUDIO_MAX_SAMPLES) {
		frames = MAME_AUDIO_MAX_SAMPLES;
	}
	if (frames * 4 > available) {
		frames = available / 4;
	}
	if (frames <= 0) {
		return 0;
	}
	bytes = frames * 4;
	result = audsrv_play_audio((const char*)mame_audio_queue + (size_t)mame_audio_queue_head * 4u, bytes);
	if (result < 0) {
		return result;
	}
	mame_audio_queue_head = (mame_audio_queue_head + frames) & MAME_AUDIO_QUEUE_MASK;
	mame_audio_queue_count -= frames;
	return frames;
}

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

typedef struct
{
	const char* stem;
	const char* set;
} mame_archive_stem_entry_t;

static const mame_archive_stem_entry_t mame_archive_stem_sets[] = {
	{ "cde_21a", "dino" },
	{ "cde_22a", "dino" },
	{ "cde_23a", "dino" },
	{ "cdj_21a", "dinoj" },
	{ "cdj_22a", "dinoj" },
	{ "cdj_23a", "dinoj" },
	{ "cdt_21", "dinoa" },
	{ "cdt_22", "dinoa" },
	{ "cdt_23", "dinoa" },
	{ "cdu_21a", "dinou" },
	{ "cdu_22a", "dinou" },
	{ "cdu_23a", "dinou" },
	{ "mbde_20", "mbombrd" },
	{ "mbde_21", "mbombrd" },
	{ "mbde_24", "mbombrd" },
	{ "mbde_25", "mbombrd" },
	{ "mbde_26", "mbombrd" },
	{ "mbde_27", "mbombrd" },
	{ "mbde_28", "mbombrd" },
	{ "mbde_29", "mbombrd" },
	{ "mbde_30", "mbombrd" },
	{ "mbde_31", "mbombrd" },
	{ "mbdj_20", "mbombrdj" },
	{ "mbdj_21", "mbombrdj" },
	{ "mbdj_24", "mbombrdj" },
	{ "mbdj_25", "mbombrdj" },
	{ "mbdj_26", "mbombrdj" },
	{ "mbdj_27", "mbombrdj" },
	{ "mbdj_28", "mbombrdj" },
	{ "mbdj_29", "mbombrdj" },
	{ "mbdj_30", "mbombrdj" },
	{ "mbdj_31", "mbombrdj" },
	{ "mbe_20a", "slammast" },
	{ "mbe_21a", "slammast" },
	{ "mbe_23e", "slammast" },
	{ "mbe_24b", "slammast" },
	{ "mbe_25b", "slammast" },
	{ "mbe_28b", "slammast" },
	{ "mbe_29b", "slammast" },
	{ "mbj_20a", "mbomberj" },
	{ "mbj_21a", "mbomberj" },
	{ "mbj_22b", "mbomberj" },
	{ "mbj_23e", "mbomberj" },
	{ "mbu_20a", "slammastu" },
	{ "mbu_21a", "slammastu" },
	{ "mbu_23e", "slammastu" },
	{ "mbu_24b", "slammastu" },
	{ "mbu_25b", "slammastu" },
	{ "mbu_28b", "slammastu" },
	{ "mbu_29b", "slammastu" },
	{ "ps_21", "punisher" },
	{ "pse_24", "punisher" },
	{ "pse_25", "punisher" },
	{ "pse_26", "punisher" },
	{ "pse_27", "punisher" },
	{ "pse_28", "punisher" },
	{ "pse_29", "punisher" },
	{ "pse_30", "punisher" },
	{ "pse_31", "punisher" },
	{ "psh_24", "punisherh" },
	{ "psh_25", "punisherh" },
	{ "psh_26", "punisherh" },
	{ "psh_27", "punisherh" },
	{ "psh_28", "punisherh" },
	{ "psh_29", "punisherh" },
	{ "psh_30", "punisherh" },
	{ "psh_31", "punisherh" },
	{ "psj_21", "punisherj" },
	{ "psj_22", "punisherj" },
	{ "psj_23", "punisherj" },
	{ "psu_24", "punisheru" },
	{ "psu_25", "punisheru" },
	{ "psu_26", "punisheru" },
	{ "psu_27", "punisheru" },
	{ "psu_28", "punisheru" },
	{ "psu_29", "punisheru" },
	{ "psu_30", "punisheru" },
	{ "psu_31", "punisheru" },
	{ "tk2a_22c", "wofa" },
	{ "tk2a_23c", "wofa" },
	{ "tk2e_22b", "wofr1" },
	{ "tk2e_22c", "wof" },
	{ "tk2e_23b", "wofr1" },
	{ "tk2e_23c", "wof" },
	{ "tk2j_22c", "wofj" },
	{ "tk2j_23c", "wofj" },
	{ "tk2u_22c", "wofu" },
	{ "tk2u_23c", "wofu" },
};

const char* mame_get_archive_title(const char* archive_path) {
	struct archive* a;
	struct archive_entry* entry;
	mame_archive_io_t* io = &mame_archive_io;
	const char* set_name = NULL;
	int result;

	if (archive_path == NULL) {
		return NULL;
	}
	a = mame_archive_open(archive_path, io);
	if (a == NULL) {
		return NULL;
	}
	while (set_name == NULL) {
		result = archive_read_next_header(a, &entry);
		if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
			break;
		}
		if (archive_entry_filetype(entry) == AE_IFDIR) {
			continue;
		}
		{
			const char* name = archive_entry_pathname(entry);

			for (size_t i = 0; i < (sizeof(mame_archive_stem_sets) / sizeof(mame_archive_stem_sets[0])); i++) {
				if (mame_archive_entry_has_stem(name, mame_archive_stem_sets[i].stem)) {
					set_name = mame_archive_stem_sets[i].set;
					break;
				}
			}
		}
	}
	mame_archive_release(a, io);
	return (set_name != NULL) ? mame_get_game_title(set_name) : NULL;
}

static int mame_load_archive_into_romset(const char* path, int* matched_out) {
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
	*matched_out += matched;
	return 0;
}

static void mame_archive_stem(const char* path, char* out, size_t out_size) {
	const char* base = path;
	const char* end;
	size_t length;

	for (const char* p = path; *p != '\0'; p++) {
		if ((*p == '/') || (*p == '\\')) {
			base = p + 1;
		}
	}
	end = base;
	for (const char* p = base; *p != '\0'; p++) {
		if (*p == '.') {
			end = p;
		}
	}
	length = (size_t)(end - base);
	if (length >= out_size) {
		length = out_size - 1u;
	}
	for (size_t i = 0; i < length; i++) {
		char c = base[i];

		if ((c >= 'A') && (c <= 'Z')) {
			c = (char)(c - 'A' + 'a');
		}
		out[i] = c;
	}
	out[length] = '\0';
}

static int mame_build_parent_path(const char* path, const char* parent, char* out, size_t out_size) {
	const char* slash = NULL;
	const char* base = path;
	const char* extension = NULL;
	size_t dir_len;
	struct stat st;

	for (const char* p = path; *p != '\0'; p++) {
		if ((*p == '/') || (*p == '\\')) {
			slash = p;
		}
	}
	if (slash != NULL) {
		dir_len = (size_t)(slash - path + 1);
		base = slash + 1;
	} else {
		dir_len = 0;
	}
	for (const char* p = base; *p != '\0'; p++) {
		if (*p == '.') {
			extension = p;
		}
	}
	if (extension != NULL) {
		snprintf(out, out_size, "%.*s%s%s", (int)dir_len, path, parent, extension);
		if (stat(out, &st) == 0) {
			return 0;
		}
	}
	snprintf(out, out_size, "%.*s%s.zip", (int)dir_len, path, parent);
	if (stat(out, &st) == 0) {
		return 0;
	}
	return -1;
}

static int mame_load_romset(const char* path) {
	char set_name[64];
	char parent_path[256];
	int matched = 0;
	int result;
	const char* parent;

	mame_archive_stem(path, set_name, sizeof(set_name));
	cps1_romset_begin();
	cps1_romset_set_target(set_name);
	parent = cps1_romset_parent(set_name);
	if ((parent != NULL) && (mame_build_parent_path(path, parent, parent_path, sizeof(parent_path)) == 0)) {
		LOG("MAME: Loading parent ROM archive '%s' for set '%s'\n", parent_path, set_name);
		result = mame_load_archive_into_romset(parent_path, &matched);
		if (result != 0) {
			return result;
		}
	}
	result = mame_load_archive_into_romset(path, &matched);
	if (result != 0) {
		return result;
	}
	if (cps1_romset_finish() != 0) {
		snprintf(mame_last_error, sizeof(mame_last_error), "Incomplete or unsupported CPS1 ROM set: %s (matched %u of %u required entries)", path, (unsigned int)cps1_romset_found_count(), (unsigned int)cps1_romset_required_count());
		return -6;
	}
	LOG("MAME: Loaded %s (%d ROM entries) from %s\n", cps1_romset_name(), matched, path);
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

static char* mame_fmt_tenths(char* p, uint32_t v) {
	uint32_t whole = v / 10u;

	if (whole > 999u) {
		whole = 999u;
	}
	p = mame_fmt_dec(p, whole);
	*p++ = '.';
	*p++ = (char)('0' + (v % 10u));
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

	p = line;
	p = mame_fmt_str(p, "M68:");
	p = mame_fmt_tenths(p, mame_prof_tenths[0]);
	p = mame_fmt_str(p, " Z80:");
	p = mame_fmt_tenths(p, mame_prof_tenths[1]);
	p = mame_fmt_str(p, " DSP:");
	p = mame_fmt_tenths(p, mame_prof_tenths[2]);
	p = mame_fmt_str(p, " REN:");
	p = mame_fmt_tenths(p, mame_prof_tenths[3]);
	*p = '\0';
	mame_fb_text(fb, fb_width, 4, y, max_x, line, fg);
	y += line_height;

	p = line;
	p = mame_fmt_str(p, "AUD:");
	p = mame_fmt_tenths(p, mame_prof_tenths[4]);
	p = mame_fmt_str(p, " WAI:");
	p = mame_fmt_tenths(p, mame_prof_tenths[5]);
	p = mame_fmt_str(p, " TOT:");
	p = mame_fmt_tenths(p, mame_prof_tenths[6]);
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
	int prof_was_visible = 0;
	uint64_t prof_window_start = 0;
	uint64_t prof_acc_m68k = 0;
	uint64_t prof_acc_z80 = 0;
	uint64_t prof_acc_dsp = 0;
	uint64_t prof_acc_render = 0;
	uint64_t prof_acc_audio = 0;
	uint64_t prof_acc_wait = 0;
	uint64_t prof_acc_total = 0;
	int prof_frames = 0;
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
	mame_audio_queue_reset();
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
	cps1_profile_enabled = 0;
	memset(mame_prof_tenths, 0, sizeof(mame_prof_tenths));

	while (1) {
		uint64_t frame_t0 = 0;
		uint64_t before_m68k = 0;
		uint64_t before_z80 = 0;
		uint64_t before_dsp = 0;
		int prof;

		readPads();

		if (getKeyPressed(KEY_START) && getKeyPressed(KEY_SELECT)) {
			break;
		}
		if (getKeyOn(KEY_R2)) {
			diag_visible = !diag_visible;
		}
		prof = diag_visible;
		if (prof && !prof_was_visible) {
			prof_window_start = GetTimerSystemTime();
			prof_acc_m68k = 0;
			prof_acc_z80 = 0;
			prof_acc_dsp = 0;
			prof_acc_render = 0;
			prof_acc_audio = 0;
			prof_acc_wait = 0;
			prof_acc_total = 0;
			prof_frames = 0;
			mame_prof_tenths[0] = mame_prof_tenths[1] = mame_prof_tenths[2] = 0;
			mame_prof_tenths[3] = mame_prof_tenths[4] = mame_prof_tenths[5] = mame_prof_tenths[6] = 0;
		}
		prof_was_visible = prof;
		cps1_profile_enabled = prof;
		if (prof) {
			frame_t0 = GetTimerSystemTime();
			before_m68k = cps1_profile_m68k;
			before_z80 = cps1_profile_z80;
			before_dsp = cps1_profile_dsp;
		}
		mame_update_input();
		cps1_run_frame();
		if (prof) {
			prof_acc_m68k += cps1_profile_m68k - before_m68k;
			prof_acc_z80 += cps1_profile_z80 - before_z80;
			prof_acc_dsp += cps1_profile_dsp - before_dsp;
		}
		{
			uint64_t render_t0 = prof ? GetTimerSystemTime() : 0;
			cps1_render_frame(mame_framebuffer, MAME_FB_TEX_WIDTH);
			if (prof) {
				prof_acc_render += GetTimerSystemTime() - render_t0;
			}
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
		if (diag_visible || g_cps1.cpu.fault) {
			mame_draw_diagnostics(mame_framebuffer, MAME_FB_TEX_WIDTH, rom_name, rom_size, frame, fps_tenths);
		}
		/* 48000 * 262 * 768 / 12000000 = 804.864 samples per video frame.
		   Keep the exact fractional rate so audio never drifts or blocks the
		   emulator with growing audsrv latency. */
		{
			int samples = 804;
			uint64_t audio_t0 = prof ? GetTimerSystemTime() : 0;

			audio_frac += 108;
			samples += audio_frac / 125;
			audio_frac %= 125;
			cps1_qsound_fill_audio(mame_audio_buffer, samples);
			if (prof) {
				prof_acc_audio += GetTimerSystemTime() - audio_t0;
			}
			mame_audio_queue_push(mame_audio_buffer, samples);
			mame_audio_queue_submit();
		}

		rmStartFrameNoClear();
		fbtex.Vram = 0;
		rmDrawPixmapRegion(&fbtex, 0, 0, 640, 480, 0, 0, MAME_FB_TEX_WIDTH, MAME_FB_TEX_HEIGHT, gDefaultCol);
		rmEndFrame();
		if (prof) {
			uint64_t now = GetTimerSystemTime();

			prof_acc_total += now - frame_t0;
			prof_frames++;
			if ((now - prof_window_start) >= 73728000ull) {
				uint64_t scale = (uint64_t)prof_frames * 147456ull;

				mame_prof_tenths[0] = (uint32_t)((prof_acc_m68k * 10ull) / scale);
				mame_prof_tenths[1] = (uint32_t)((prof_acc_z80 * 10ull) / scale);
				mame_prof_tenths[2] = (uint32_t)((prof_acc_dsp * 10ull) / scale);
				mame_prof_tenths[3] = (uint32_t)((prof_acc_render * 10ull) / scale);
				mame_prof_tenths[4] = (uint32_t)((prof_acc_audio * 10ull) / scale);
				mame_prof_tenths[5] = (uint32_t)((prof_acc_wait * 10ull) / scale);
				mame_prof_tenths[6] = (uint32_t)((prof_acc_total * 10ull) / scale);
				prof_window_start = now;
				prof_acc_m68k = 0;
				prof_acc_z80 = 0;
				prof_acc_dsp = 0;
				prof_acc_render = 0;
				prof_acc_audio = 0;
				prof_acc_wait = 0;
				prof_acc_total = 0;
				prof_frames = 0;
			}
		}
	}

	while (mame_audio_queue_count > 0) {
		int frames = mame_audio_queue_count;
		int bytes;

		if (frames > MAME_AUDIO_MAX_SAMPLES) {
			frames = MAME_AUDIO_MAX_SAMPLES;
		}
		bytes = frames * 4;

		audsrv_wait_audio(bytes);
		while (mame_audio_queue_count > 0) {
			if (mame_audio_queue_submit() <= 0) {
				break;
			}
		}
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
