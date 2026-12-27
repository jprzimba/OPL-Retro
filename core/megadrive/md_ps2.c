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

int megadrive_run(const char *rom_path)
{
    int fd, size, result = 0;
    uint8_t *rom = NULL;
    GSTEXTURE fbtex;
    const char *rom_name;
    uint32_t frame = 0;
    int diag_visible = 1;
    int diag_frames = 180;
    uint8_t diag_bg = 0;
    uint8_t diag_fg = 63;
    int fps_tenths = 0;
    int fps_frames = 0;
    int clut_dirty = 1;
    int palette_ready = 0;
    uint16_t last_cram[64];
    clock_t fps_start = clock();

    md_last_error[0] = '\0';
    LOG("MEGADRIVE: Loading ROM '%s'\n", rom_path);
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
    while (1) {
        int width, height;

        readPads();

        if (getKeyPressed(KEY_START) && getKeyPressed(KEY_SELECT))
            break;

        if (getKeyOn(KEY_SELECT))
            diag_visible = !diag_visible;

        md_update_input();
        md_run_frame(md_framebuffer, MD_FB_TEX_WIDTH);
        {
            int samples = MD_AUDIO_SAMPLES_PER_FRAME;
            int bytes = samples * 4;

            md_sound_generate(md_audio_buffer, samples);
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

        if (diag_visible || (diag_frames > 0) || g_md.cpu.fault) {
            md_draw_diagnostics(md_framebuffer, MD_FB_TEX_WIDTH, diag_bg, diag_fg, rom_name, size, frame, width,
                                height, fps_tenths);
            if (diag_frames > 0)
                diag_frames--;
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
