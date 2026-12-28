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
#include "md.h"
#include "md_sound.h"
#include "megadrive.h"
#include "md_font5x7.h"

#include <archive.h>
#include <archive_entry.h>

#if defined(__GNUC__)
#define MD_PS2_NOINLINE __attribute__((noinline, noclone))
#else
#define MD_PS2_NOINLINE
#endif

#define MD_FB_TEX_WIDTH            320
#define MD_FB_TEX_HEIGHT           240
#define MD_AUDIO_SAMPLE_RATE       48000
/* 48 kHz / 59.925 Hz NTSC frame rate; keeps sound locked to the emulated
 * 68k frame clock instead of using wall-clock time (which feeds slowdown back
 * into more audio work and makes performance collapse). */
#define MD_AUDIO_SAMPLES_PER_FRAME 801
#define MD_AUDIO_MAX_SAMPLES       2400

static uint8_t md_framebuffer[MD_FB_TEX_WIDTH * MD_FB_TEX_HEIGHT] __attribute__((aligned(64)));
static uint16_t md_clut[256] __attribute__((aligned(64)));
static int16_t md_audio_buffer[MD_AUDIO_MAX_SAMPLES * 2] __attribute__((aligned(64)));
static char md_last_error[256];

const char *megadrive_get_error(void)
{
    return md_last_error;
}

#define MD_ARCHIVE_IO_BUFFER_SIZE 16384

typedef struct
{
    int fd;
    la_int64_t size;
    unsigned char buffer[MD_ARCHIVE_IO_BUFFER_SIZE];
} md_archive_io_t;

static md_archive_io_t md_archive_io;

static int md_ci_matches(const char *text, size_t length, const char *literal)
{
    size_t literalLength = strlen(literal);

    if (length != literalLength)
        return 0;

    for (size_t i = 0; i < length; i++) {
        char a = text[i];
        char b = literal[i];

        if ((a >= 'A') && (a <= 'Z'))
            a = (char)(a - 'A' + 'a');
        if ((b >= 'A') && (b <= 'Z'))
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return 0;
    }

    return 1;
}

static int md_path_ends_with_ci(const char *path, const char *suffix)
{
    size_t pathLength = strlen(path);
    size_t suffixLength = strlen(suffix);

    if (pathLength <= suffixLength)
        return 0;
    return md_ci_matches(path + pathLength - suffixLength, suffixLength, suffix);
}

static int md_is_archive_path(const char *path)
{
    return md_path_ends_with_ci(path, ".zip") || md_path_ends_with_ci(path, ".rar") ||
           md_path_ends_with_ci(path, ".7z");
}

static const char *md_path_basename(const char *path)
{
    const char *base = path;

    for (const char *p = path; *p != '\0'; p++) {
        if ((*p == '/') || (*p == '\\'))
            base = p + 1;
    }

    return base;
}

static int md_archive_path_has_junk_component(const char *path)
{
    const char *p = path;

    while (*p != '\0') {
        const char *start;

        while ((*p == '/') || (*p == '\\'))
            p++;
        start = p;
        while ((*p != '\0') && (*p != '/') && (*p != '\\'))
            p++;
        if ((p > start) && md_ci_matches(start, (size_t)(p - start), "__MACOSX"))
            return 1;
    }

    return 0;
}

static int md_archive_entry_is_rom(struct archive_entry *entry)
{
    const char *path = archive_entry_pathname(entry);
    const char *base;
    const char *dot;
    size_t length;
    unsigned int type;

    if ((path == NULL) || (path[0] == '\0'))
        return 0;

    length = strlen(path);
    if ((path[length - 1] == '/') || (path[length - 1] == '\\'))
        return 0;

    type = (unsigned int)archive_entry_filetype(entry);
    if (type == (unsigned int)AE_IFDIR)
        return 0;
    if ((type != 0) && (type != (unsigned int)AE_IFREG))
        return 0;

    if (md_archive_path_has_junk_component(path))
        return 0;

    base = md_path_basename(path);
    if ((base[0] == '\0') || (base[0] == '.'))
        return 0;

    dot = strrchr(base, '.');
    if ((dot == NULL) || (dot == base))
        return 0;

    length = strlen(dot);
    return md_ci_matches(dot, length, ".bin") || md_ci_matches(dot, length, ".md") ||
           md_ci_matches(dot, length, ".smd") || md_ci_matches(dot, length, ".gen");
}

static la_ssize_t md_archive_read_cb(struct archive *a, void *client_data, const void **buffer)
{
    md_archive_io_t *io = (md_archive_io_t *)client_data;
    ssize_t length;

    length = read(io->fd, io->buffer, sizeof(io->buffer));
    if (length < 0) {
        archive_set_error(a, errno, "Failed to read archive");
        return -1;
    }

    *buffer = io->buffer;
    return (la_ssize_t)length;
}

static la_int64_t md_archive_skip_cb(struct archive *a, void *client_data, la_int64_t request)
{
    md_archive_io_t *io = (md_archive_io_t *)client_data;
    off_t current;
    off_t target;

    (void)a;

    if (request <= 0)
        return 0;

    current = lseek(io->fd, 0, SEEK_CUR);
    if ((current < 0) || (current >= io->size))
        return 0;

    if (request > (io->size - (la_int64_t)current))
        target = (off_t)io->size;
    else
        target = (off_t)(current + request);

    if (lseek(io->fd, target, SEEK_SET) < 0)
        return 0;

    return (la_int64_t)(target - current);
}

static la_int64_t md_archive_seek_cb(struct archive *a, void *client_data, la_int64_t offset, int whence)
{
    md_archive_io_t *io = (md_archive_io_t *)client_data;
    off_t position;

    position = lseek(io->fd, (off_t)offset, whence);
    if (position < 0) {
        archive_set_error(a, errno, "Failed to seek in archive");
        return ARCHIVE_FATAL;
    }

    return (la_int64_t)position;
}

static int md_archive_close_cb(struct archive *a, void *client_data)
{
    md_archive_io_t *io = (md_archive_io_t *)client_data;

    (void)a;

    if (io->fd >= 0) {
        close(io->fd);
        io->fd = -1;
    }

    return ARCHIVE_OK;
}

static void md_archive_release(struct archive *a, md_archive_io_t *io)
{
    if (a != NULL)
        archive_read_free(a);

    if (io->fd >= 0) {
        close(io->fd);
        io->fd = -1;
    }
}

static struct archive *md_archive_open(const char *path, md_archive_io_t *io)
{
    struct archive *a;
    const char *error;

    io->fd = open(path, O_RDONLY);
    if (io->fd < 0) {
        snprintf(md_last_error, sizeof(md_last_error), "Cannot open archive: %s", path);
        return NULL;
    }

    io->size = lseek(io->fd, 0, SEEK_END);
    if (io->size < 0) {
        close(io->fd);
        io->fd = -1;
        snprintf(md_last_error, sizeof(md_last_error), "Cannot determine archive size: %s", path);
        return NULL;
    }
    lseek(io->fd, 0, SEEK_SET);

    a = archive_read_new();
    if (a == NULL) {
        close(io->fd);
        io->fd = -1;
        snprintf(md_last_error, sizeof(md_last_error), "Not enough memory to open archive: %s", path);
        return NULL;
    }

    archive_read_support_filter_none(a);
    archive_read_support_format_zip(a);
    archive_read_support_format_rar(a);
    archive_read_support_format_rar5(a);
    archive_read_support_format_7zip(a);
    archive_read_set_callback_data(a, io);
    archive_read_set_read_callback(a, md_archive_read_cb);
    archive_read_set_skip_callback(a, md_archive_skip_cb);
    archive_read_set_seek_callback(a, md_archive_seek_cb);
    archive_read_set_close_callback(a, md_archive_close_cb);

    if (archive_read_open1(a) != ARCHIVE_OK) {
        error = archive_error_string(a);
        snprintf(md_last_error, sizeof(md_last_error), "Cannot read archive: %s (%s)", path,
                 (error != NULL) ? error : "invalid or unsupported archive");
        md_archive_release(a, io);
        return NULL;
    }

    return a;
}

static int md_archive_find_rom(const char *path, int *entry_index, int *size_known, long long *rom_size)
{
    struct archive *a;
    struct archive_entry *entry;
    md_archive_io_t *io = &md_archive_io;
    int result;
    int index = 0;
    int best_index = -1;
    int best_known = 0;
    long long best_size = 0;
    int saw_oversize = 0;
    long long oversize_size = 0;

    a = md_archive_open(path, io);
    if (a == NULL)
        return -1;

    while (1) {
        const char *error;

        result = archive_read_next_header(a, &entry);
        if (result == ARCHIVE_EOF)
            break;
        if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
            error = archive_error_string(a);
            snprintf(md_last_error, sizeof(md_last_error), "Failed to read archive: %s (%s)", path,
                     (error != NULL) ? error : "corrupt or unsupported archive");
            md_archive_release(a, io);
            return -2;
        }

        if (md_archive_entry_is_rom(entry)) {
            int known = archive_entry_size_is_set(entry) ? 1 : 0;
            long long size = known ? (long long)archive_entry_size(entry) : 0;

            if (known && (size <= 0)) {
                index++;
                continue;
            }

            if (known && (size > MD_MAX_ROM_SIZE)) {
                saw_oversize = 1;
                if (size > oversize_size)
                    oversize_size = size;
            } else if ((best_index < 0) || (!best_known && known) ||
                       (known && best_known && (size > best_size))) {
                best_index = index;
                best_known = known;
                best_size = size;
            }
        }

        index++;
    }

    md_archive_release(a, io);

    if (best_index < 0) {
        if (saw_oversize) {
            snprintf(md_last_error, sizeof(md_last_error), "ROM too large: %lld bytes (max %d)", oversize_size,
                     MD_MAX_ROM_SIZE);
        } else {
            snprintf(md_last_error, sizeof(md_last_error), "No Mega Drive ROM found in archive: %s", path);
        }
        return -1;
    }

    *entry_index = best_index;
    *size_known = best_known;
    *rom_size = best_size;
    return 0;
}

static int md_archive_extract_entry(const char *path, int target_index, uint8_t **out_rom, int *out_size)
{
    struct archive *a;
    struct archive_entry *entry;
    md_archive_io_t *io = &md_archive_io;
    const char *error;
    uint8_t *rom = NULL;
    size_t total = 0;
    int result;
    int index = 0;
    int known;
    long long entry_size;

    a = md_archive_open(path, io);
    if (a == NULL)
        return -1;

    while (1) {
        result = archive_read_next_header(a, &entry);
        if (result == ARCHIVE_EOF) {
            snprintf(md_last_error, sizeof(md_last_error), "ROM entry not found in archive: %s", path);
            md_archive_release(a, io);
            return -2;
        }
        if ((result != ARCHIVE_OK) && (result != ARCHIVE_WARN)) {
            error = archive_error_string(a);
            snprintf(md_last_error, sizeof(md_last_error), "Failed to read archive: %s (%s)", path,
                     (error != NULL) ? error : "corrupt or unsupported archive");
            md_archive_release(a, io);
            return -2;
        }
        if (index == target_index)
            break;
        index++;
    }

    LOG("MEGADRIVE: Reading archive entry '%s'\n", archive_entry_pathname(entry));

    known = archive_entry_size_is_set(entry) ? 1 : 0;
    entry_size = known ? (long long)archive_entry_size(entry) : 0;

    if (known) {
        if (entry_size <= 0) {
            snprintf(md_last_error, sizeof(md_last_error), "ROM entry is empty in archive: %s", path);
            md_archive_release(a, io);
            return -2;
        }
        if (entry_size > MD_MAX_ROM_SIZE) {
            snprintf(md_last_error, sizeof(md_last_error), "ROM too large: %lld bytes (max %d)", entry_size,
                     MD_MAX_ROM_SIZE);
            md_archive_release(a, io);
            return -2;
        }

        rom = (uint8_t *)malloc((size_t)entry_size);
        if (rom == NULL) {
            snprintf(md_last_error, sizeof(md_last_error), "Not enough memory to load ROM (%lld bytes)", entry_size);
            md_archive_release(a, io);
            return -3;
        }

        while (total < (size_t)entry_size) {
            la_ssize_t length = archive_read_data(a, rom + total, (size_t)entry_size - total);

            if (length < 0) {
                error = archive_error_string(a);
                snprintf(md_last_error, sizeof(md_last_error), "Failed to extract ROM from archive: %s (%s)", path,
                         (error != NULL) ? error : "read error");
                free(rom);
                md_archive_release(a, io);
                return -4;
            }
            if (length == 0)
                break;
            total += (size_t)length;
        }

        if (total != (size_t)entry_size) {
            snprintf(md_last_error, sizeof(md_last_error), "Failed to read ROM from archive (%lld of %lld bytes)",
                     (long long)total, entry_size);
            free(rom);
            md_archive_release(a, io);
            return -4;
        }
    } else {
        size_t capacity = 64 * 1024;

        rom = (uint8_t *)malloc(capacity);
        if (rom == NULL) {
            snprintf(md_last_error, sizeof(md_last_error), "Not enough memory to load ROM (%d bytes)", (int)capacity);
            md_archive_release(a, io);
            return -3;
        }

        while (1) {
            la_ssize_t length;

            if (total == capacity) {
                if (capacity >= MD_MAX_ROM_SIZE) {
                    uint8_t probe;

                    length = archive_read_data(a, &probe, 1);
                    if (length < 0) {
                        error = archive_error_string(a);
                        snprintf(md_last_error, sizeof(md_last_error),
                                 "Failed to extract ROM from archive: %s (%s)", path,
                                 (error != NULL) ? error : "read error");
                        free(rom);
                        md_archive_release(a, io);
                        return -4;
                    }
                    if (length > 0) {
                        snprintf(md_last_error, sizeof(md_last_error), "ROM too large: %lld bytes (max %d)",
                                 (long long)total + 1, MD_MAX_ROM_SIZE);
                        free(rom);
                        md_archive_release(a, io);
                        return -2;
                    }
                    break;
                }

                {
                    size_t new_capacity = capacity * 2;
                    uint8_t *tmp;

                    if (new_capacity > MD_MAX_ROM_SIZE)
                        new_capacity = MD_MAX_ROM_SIZE;
                    tmp = (uint8_t *)realloc(rom, new_capacity);
                    if (tmp == NULL) {
                        snprintf(md_last_error, sizeof(md_last_error), "Not enough memory to load ROM (%d bytes)",
                                 (int)new_capacity);
                        free(rom);
                        md_archive_release(a, io);
                        return -3;
                    }
                    rom = tmp;
                    capacity = new_capacity;
                }
            }

            length = archive_read_data(a, rom + total, capacity - total);
            if (length < 0) {
                error = archive_error_string(a);
                snprintf(md_last_error, sizeof(md_last_error), "Failed to extract ROM from archive: %s (%s)", path,
                         (error != NULL) ? error : "read error");
                free(rom);
                md_archive_release(a, io);
                return -4;
            }
            if (length == 0)
                break;
            total += (size_t)length;
        }

        if (total == 0) {
            snprintf(md_last_error, sizeof(md_last_error), "ROM entry is empty in archive: %s", path);
            free(rom);
            md_archive_release(a, io);
            return -2;
        }
    }

    md_archive_release(a, io);
    *out_rom = rom;
    *out_size = (int)total;
    return 0;
}

static int md_archive_load_rom(const char *path, uint8_t **out_rom, int *out_size)
{
    int entry_index = -1;
    int size_known = 0;
    long long rom_size = 0;

    if (md_archive_find_rom(path, &entry_index, &size_known, &rom_size) != 0)
        return -1;

    LOG("MEGADRIVE: Selected archive entry #%d (%s size %lld)\n", entry_index,
        size_known ? "known" : "unknown", rom_size);
    return md_archive_extract_entry(path, entry_index, out_rom, out_size);
}

static void md_update_input(void)
{
    uint16_t pad = 0;

    if (getKeyPressed(KEY_UP))
        pad |= 1u << 0;
    if (getKeyPressed(KEY_DOWN))
        pad |= 1u << 1;
    if (getKeyPressed(KEY_LEFT))
        pad |= 1u << 2;
    if (getKeyPressed(KEY_RIGHT))
        pad |= 1u << 3;
    if (getKeyPressed(KEY_SQUARE))
        pad |= 1u << 4; // A
    if (getKeyPressed(KEY_CROSS))
        pad |= 1u << 5; // B
    if (getKeyPressed(KEY_CIRCLE))
        pad |= 1u << 6; // C
    if (getKeyPressed(KEY_START))
        pad |= 1u << 7;
    if (getKeyPressed(KEY_TRIANGLE))
        pad |= 1u << 8; // X (6-button)
    if (getKeyPressed(KEY_L1))
        pad |= 1u << 9; // Y (6-button)
    if (getKeyPressed(KEY_R1))
        pad |= 1u << 10; // Z (6-button)

    g_md.pad1 = pad;
}

static MD_PS2_NOINLINE void md_fb_fill(uint8_t *fb, int fb_width, int x0, int y0, int w, int h, uint8_t color)
{
    if (w <= 0 || h <= 0)
        return;
    if ((x0 == 0) && (w == fb_width)) {
        memset(fb + (size_t)y0 * (size_t)fb_width, color, (size_t)w * (size_t)h);
        return;
    }
    for (int y = 0; y < h; y++)
        memset(fb + (size_t)(y0 + y) * (size_t)fb_width + (size_t)x0, color, (size_t)w);
}

static uint8_t md_font_rows[95][8];
static int md_font_rows_ready;

static MD_PS2_NOINLINE void md_fb_text(uint8_t *fb, int fb_width, int x, int y, int max_x, const char *str, uint8_t color)
{
    if (!md_font_rows_ready) {
        for (int ch = 0; ch < 95; ch++) {
            for (int row = 0; row < 8; row++) {
                unsigned char bits = 0;
                for (int col = 0; col < 5; col++) {
                    if (md_font5x7[ch][col] & (1u << row))
                        bits |= (unsigned char)(1u << col);
                }
                md_font_rows[ch][row] = bits;
            }
        }
        md_font_rows_ready = 1;
    }
    while (*str && (x + 5) <= max_x) {
        unsigned char c = (unsigned char)*str++;

        if ((c < 32) || (c > 126))
            c = '?';
        {
            const unsigned char *rows = md_font_rows[c - 32];

            for (int row = 0; row < 8; row++) {
                unsigned char bits = rows[row];

                if (bits) {
                    uint8_t *dst = fb + (size_t)(y + row) * (size_t)fb_width + (size_t)x;

                    if (bits & 1u)
                        dst[0] = color;
                    if (bits & 2u)
                        dst[1] = color;
                    if (bits & 4u)
                        dst[2] = color;
                    if (bits & 8u)
                        dst[3] = color;
                    if (bits & 16u)
                        dst[4] = color;
                }
            }
        }
        x += 6;
    }
}

static MD_PS2_NOINLINE void md_pick_overlay_colors(const uint16_t *clut, uint8_t *bg, uint8_t *fg)
{
    int min_luma = 0x7FFFFFFF;
    int max_luma = -1;
    int min_i = 0;
    int max_i = 63;

    for (int i = 0; i < 64; i++) {
        uint16_t c = clut[i];
        int r = c & 31;
        int g = (c >> 5) & 31;
        int b = (c >> 10) & 31;
        int luma = r * 3 + g * 6 + b;

        if (luma < min_luma) {
            min_luma = luma;
            min_i = i;
        }
        if (luma > max_luma) {
            max_luma = luma;
            max_i = i;
        }
    }
    if (min_i == max_i)
        max_i = (max_i == 63) ? 0 : 63;
    *bg = (uint8_t)min_i;
    *fg = (uint8_t)max_i;
}

static char *md_fmt_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *md_fmt_dec(char *p, unsigned int v)
{
    char tmp[12];
    int n = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v);
    while (n)
        *p++ = tmp[--n];
    return p;
}

static char *md_fmt_hex(char *p, uint32_t v, int digits)
{
    static const char hex[] = "0123456789ABCDEF";

    for (int i = digits - 1; i >= 0; i--)
        *p++ = hex[(v >> (i * 4)) & 0xFu];
    return p;
}

static MD_PS2_NOINLINE void md_draw_diagnostics(uint8_t *fb, int fb_width, uint8_t bg, uint8_t fg,
                                                const char *rom_name, int rom_size, uint32_t frame, int width,
                                                int height, int fps_tenths)
{
    char line[96];
    char *p;
    int y = 3;
    const int max_x = (width < fb_width ? width : fb_width) - 2;
    const int line_height = 9;

    md_fb_fill(fb, fb_width, 0, 0, width, 58, bg);

    md_fb_text(fb, fb_width, 4, y, max_x, "OPL Retro - Mega Drive", fg);
    y += line_height;

    if (g_md.cpu.fault) {
        p = line;
        p = md_fmt_str(p, "FAULT VEC:");
        p = md_fmt_dec(p, (unsigned int)g_md.cpu.fault_vector);
        p = md_fmt_str(p, " PC:");
        p = md_fmt_hex(p, g_md.cpu.fault_pc, 8);
        p = md_fmt_str(p, " OP:");
        p = md_fmt_hex(p, g_md.cpu.fault_opcode, 4);
        *p = '\0';
        md_fb_text(fb, fb_width, 4, y, max_x, line, fg);
        y += line_height;
    }

    p = line;
    p = md_fmt_str(p, "ROM: ");
    if (rom_name) {
        for (int i = 0; (i < 36) && rom_name[i]; i++)
            *p++ = rom_name[i];
    }
    p = md_fmt_str(p, " (");
    p = md_fmt_dec(p, (unsigned int)rom_size);
    p = md_fmt_str(p, ")");
    *p = '\0';
    md_fb_text(fb, fb_width, 4, y, max_x, line, fg);
    y += line_height;

    p = line;
    p = md_fmt_str(p, "CPU PC:");
    p = md_fmt_hex(p, g_md.cpu.pc, 8);
    p = md_fmt_str(p, " SR:");
    p = md_fmt_hex(p, g_md.cpu.sr, 4);
    p = md_fmt_str(p, " SP:");
    p = md_fmt_hex(p, g_md.cpu.a[7], 8);
    *p = '\0';
    md_fb_text(fb, fb_width, 4, y, max_x, line, fg);
    y += line_height;

    p = line;
    p = md_fmt_str(p, "VDP:");
    p = md_fmt_str(p, (g_md.vdp.regs[1] & 0x40) ? "ON " : "OFF");
    *p++ = ' ';
    p = md_fmt_dec(p, (unsigned int)width);
    *p++ = 'x';
    p = md_fmt_dec(p, (unsigned int)height);
    p = md_fmt_str(p, " R1:");
    p = md_fmt_hex(p, g_md.vdp.regs[1], 2);
    p = md_fmt_str(p, " F:");
    p = md_fmt_dec(p, frame);
    *p = '\0';
    md_fb_text(fb, fb_width, 4, y, max_x, line, fg);
    y += line_height;

    p = line;
    p = md_fmt_str(p, "VB:");
    p = md_fmt_dec(p, g_md.vdp.vblank_active ? 1u : 0u);
    p = md_fmt_str(p, " VI:");
    p = md_fmt_dec(p, (g_md.vdp.status & 0x80) ? 1u : 0u);
    p = md_fmt_str(p, " FPS:");
    p = md_fmt_dec(p, (unsigned int)(fps_tenths / 10));
    *p++ = '.';
    p = md_fmt_dec(p, (unsigned int)(fps_tenths % 10));
    *p++ = ' ';
    p = md_fmt_str(p, g_md.cpu.halted ? "HALT" : (g_md.cpu.stopped ? "STOP" : "RUN"));
    *p = '\0';
    md_fb_text(fb, fb_width, 4, y, max_x, line, fg);
    y += line_height;

    md_fb_text(fb, fb_width, 4, y, max_x, "SELECT:diag START+SELECT:exit", fg);
}

/* Playback-stage gain so Mega Drive output sits in the same loudness range as
 * OPL menu audio and TV sources. Kept outside md_sound_generate() so host WAV
 * regression checks remain bit-identical. */
static MD_PS2_NOINLINE void md_audio_scale(int16_t *buf, int samples)
{
    int count = samples * 2;

    for (int i = 0; i < count; i++) {
        int32_t v = ((int32_t)buf[i] * 3) >> 1;

        if (v > 32767)
            v = 32767;
        else if (v < -32768)
            v = -32768;
        buf[i] = (int16_t)v;
    }
}

int megadrive_run(const char *rom_path)
{
    int fd, size, result = 0;
    uint8_t *rom = NULL;
    GSTEXTURE fbtex;
    const char *rom_name;
    uint32_t frame = 0;
    int diag_visible = 0;
    uint8_t diag_bg = 0;
    uint8_t diag_fg = 63;
    int fps_tenths = 0;
    int fps_frames = 0;
    int tex_stride = 0;
    int clut_dirty = 1;
    int palette_ready = 0;
    uint16_t last_cram[64];
    clock_t fps_start = clock();

    md_last_error[0] = '\0';
    LOG("MEGADRIVE: Loading ROM '%s'\n", rom_path);
    if (md_is_archive_path(rom_path)) {
        int archive_result = md_archive_load_rom(rom_path, &rom, &size);

        if (archive_result < 0)
            return archive_result;
    } else {
        fd = open(rom_path, O_RDONLY);
        if (fd < 0) {
            snprintf(md_last_error, sizeof(md_last_error), "Cannot open ROM: %s", rom_path);
            return -1;
        }

        size = getFileSize(fd);
        if (size <= 0) {
            close(fd);
            snprintf(md_last_error, sizeof(md_last_error), "ROM file is empty: %s", rom_path);
            return -2;
        }
        if (size > MD_MAX_ROM_SIZE) {
            close(fd);
            snprintf(md_last_error, sizeof(md_last_error), "ROM too large: %d bytes (max %d)", size, MD_MAX_ROM_SIZE);
            return -2;
        }

        rom = (uint8_t *)malloc((size_t)size);
        if (rom == NULL) {
            close(fd);
            snprintf(md_last_error, sizeof(md_last_error), "Not enough memory to load ROM (%d bytes)", size);
            return -3;
        }

        if (read(fd, rom, size) != size) {
            close(fd);
            free(rom);
            snprintf(md_last_error, sizeof(md_last_error), "Failed to read ROM (%d bytes)", size);
            return -4;
        }
        close(fd);
    }

    g_md.rom = rom;
    g_md.rom_size = (uint32_t)size;
    g_md.rom_mask = ((size & (size - 1)) == 0) ? (uint32_t)(size - 1) : 0;
    md_machine_reset();

    if ((g_md.cpu.pc == 0) || (g_md.cpu.pc >= 0x400000u) || (g_md.cpu.pc & 1u)) {
        snprintf(md_last_error, sizeof(md_last_error), "Invalid reset vector: PC=%08X SSP=%08X", g_md.cpu.pc, g_md.cpu.a[7]);
        g_md.rom = NULL;
        g_md.rom_size = 0;
        g_md.rom_mask = 0;
        free(rom);
        return -5;
    }

    rom_name = strrchr(rom_path, '/');
    rom_name = (rom_name != NULL) ? (rom_name + 1) : rom_path;

    memset(md_framebuffer, 0, sizeof(md_framebuffer));
    for (int i = 0; i < 256; i++)
        md_clut[i] = 0x8000;

    memset(&fbtex, 0, sizeof(fbtex));
    fbtex.Width = MD_FB_TEX_WIDTH;
    fbtex.Height = MD_FB_TEX_HEIGHT;
    fbtex.PSM = GS_PSM_T8;
    fbtex.ClutPSM = GS_PSM_CT16;
    fbtex.TBW = 0;
    fbtex.Mem = (u32 *)md_framebuffer;
    fbtex.Clut = (u32 *)md_clut;
    fbtex.Vram = 0;
    fbtex.VramClut = 0;
    fbtex.Filter = GS_FILTER_NEAREST;
    fbtex.ClutStorageMode = GS_CLUT_STORAGE_CSM1;
    fbtex.Delayed = 1;
    memset(last_cram, 0, sizeof(last_cram));

    if (isBgmPlaying())
        bgmStop();
    audsrv_stop_audio();
    audsrv_adpcm_init();
    {
        struct audsrv_fmt_t fmt;
        int audio_ret;

        fmt.freq = MD_AUDIO_SAMPLE_RATE;
        fmt.bits = 16;
        fmt.channels = 2;
        audio_ret = audsrv_set_format(&fmt);
        if (audio_ret != 0)
            LOG("MEGADRIVE: audsrv_set_format failed: %d (%s)\n", audio_ret, audsrv_get_error_string());
    }
    /* Do not inherit OPL's BGM volume (default 70% = -8.8 dB, or mute). */
    audsrv_set_volume(100);
    while (1) {
        int width, height;
        int fb_stride;

        readPads();

        if (getKeyPressed(KEY_START) && getKeyPressed(KEY_SELECT))
            break;

        if (getKeyOn(KEY_SELECT))
            diag_visible = !diag_visible;

        md_update_input();
        /* 256-pixel modes upload a 256-wide texture instead of 320, saving
         * ~25% of the per-frame EE->GS transfer on the PS2. gsKit sizes a
         * texture's VRAM block once, so free and reallocate it when a game
         * switches display width (e.g. MK3) to keep the CLUT after the new
         * texture block instead of overlapping it. */
        fb_stride = (vdp_get_width() <= 256) ? 256 : MD_FB_TEX_WIDTH;
        if (fb_stride != tex_stride) {
            if (tex_stride != 0)
                rmUnloadTexture(&fbtex);
            fbtex.Width = fb_stride;
            tex_stride = fb_stride;
        }
        md_run_frame(md_framebuffer, fb_stride);
        {
            int samples = MD_AUDIO_SAMPLES_PER_FRAME;
            int bytes = samples * 4;

            md_sound_generate(md_audio_buffer, samples);
            md_audio_scale(md_audio_buffer, samples);
            audsrv_wait_audio(bytes);
            audsrv_play_audio((const char *)md_audio_buffer, bytes);
        }
        if (!palette_ready || (memcmp(g_md.cram, last_cram, sizeof(last_cram)) != 0)) {
            vdp_get_palette(md_clut);
            md_pick_overlay_colors(md_clut, &diag_bg, &diag_fg);
            for (int i = 0; i < 64; i++) {
                if ((i & 0x18) == 8) {
                    uint16_t tmp = md_clut[i];
                    md_clut[i] = md_clut[i + 8];
                    md_clut[i + 8] = tmp;
                }
            }
            if (memcmp(g_md.cram, last_cram, sizeof(last_cram)) != 0) {
                memcpy(last_cram, g_md.cram, sizeof(last_cram));
                clut_dirty = 1;
            }
            palette_ready = 1;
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

        width = vdp_get_width();
        height = vdp_get_height();
        if (width > fb_stride)
            width = fb_stride;
        fbtex.Width = fb_stride;
        fbtex.Height = MD_FB_TEX_HEIGHT;

        if (diag_visible || g_md.cpu.fault) {
            md_draw_diagnostics(md_framebuffer, fb_stride, diag_bg, diag_fg, rom_name, size, frame, width, height,
                                fps_tenths);
        }

        rmStartFrameNoClear();
        fbtex.Vram = 0;
        if (clut_dirty) {
            fbtex.VramClut = 0;
            clut_dirty = 0;
        }
        rmDrawPixmapRegion(&fbtex, 0, 0, 640, 480, 0, 0, width, height, gDefaultCol);

        rmEndFrame();
    }

    audsrv_stop_audio();
    audioSetVolume();
    sfxInit(0);
    if (gEnableBGM)
        bgmStart();

    g_md.rom = NULL;
    g_md.rom_size = 0;
    g_md.rom_mask = 0;
    free(rom);

    LOG("MEGADRIVE: Exiting ROM\n");
    return result;
}
