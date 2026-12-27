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

#define MD_FB_TEX_WIDTH      320
#define MD_FB_TEX_HEIGHT     240
#define MD_AUDIO_SAMPLE_RATE 48000
#define MD_AUDIO_MAX_SAMPLES 2400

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

static void md_draw_diagnostics(const char *rom_name, int rom_size, uint32_t frame, int width, int height, int fps_tenths)
{
    char line[128];
    int y = 6;
    u64 white = GS_SETREG_RGBA(0xFF, 0xFF, 0xFF, 0x80);
    u64 yellow = GS_SETREG_RGBA(0xFF, 0xFF, 0x00, 0x80);
    u64 red = GS_SETREG_RGBA(0xFF, 0x40, 0x40, 0x80);

    rmDrawRect(0, 0, 640, g_md.cpu.fault ? 168 : 132, gColDarker);
    fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, "OPL Retro - Mega Drive", yellow);
    y += 18;

    if (g_md.cpu.fault) {
        snprintf(line, sizeof(line), "EMULATOR ERROR: exception vector %d", g_md.cpu.fault_vector);
        fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, line, red);
        y += 18;
        snprintf(line, sizeof(line), "FAULT PC: %08X  OPCODE: %04X", g_md.cpu.fault_pc, g_md.cpu.fault_opcode);
        fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, line, red);
        y += 18;
        fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, "Unsupported instruction or unhandled exception.", red);
        y += 18;
    }

    snprintf(line, sizeof(line), "ROM: %.56s (%d bytes)", rom_name, rom_size);
    fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, line, white);
    y += 18;
    snprintf(line, sizeof(line), "CPU PC:%08X SR:%04X SSP:%08X", g_md.cpu.pc, g_md.cpu.sr, g_md.cpu.a[7]);
    fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, line, white);
    y += 18;
    snprintf(line, sizeof(line), "VDP: %s %dx%d  reg1:%02X  Frame:%u", (g_md.vdp.regs[1] & 0x40) ? "ON " : "OFF", width, height, g_md.vdp.regs[1], (unsigned int)frame);
    fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, line, white);
    y += 18;
    snprintf(line, sizeof(line), "VB:%d  VINT:%d  FPS:%d.%d  CPU:%s", g_md.vdp.vblank_active ? 1 : 0, (g_md.vdp.status & 0x80) ? 1 : 0,
             fps_tenths / 10, fps_tenths % 10, g_md.cpu.halted ? "HALTED" : (g_md.cpu.stopped ? "STOP" : "RUN"));
    fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, line, white);
    y += 18;
    fntRenderString(gTheme->fonts[0], 12, y, ALIGN_NONE, 0, 0, "SELECT: diagnostics    START+SELECT: exit", yellow);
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
    int fps_tenths = 0;
    int fps_frames = 0;
    int clut_dirty = 1;
    uint16_t last_cram[64];
    clock_t fps_start = clock();
    clock_t audio_last;
    uint64_t audio_frac = 0;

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
    audio_last = clock();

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
            clock_t now = clock();
            uint64_t elapsed = (now > audio_last) ? (uint64_t)(now - audio_last) : 0;
            if (now > audio_last)
                audio_last = now;
            if (elapsed > 0) {
                uint64_t num = elapsed * MD_AUDIO_SAMPLE_RATE + audio_frac;
                uint32_t samples = (uint32_t)(num / (uint64_t)CLOCKS_PER_SEC);
                audio_frac = num % (uint64_t)CLOCKS_PER_SEC;
                if (samples > MD_AUDIO_MAX_SAMPLES) {
                    samples = MD_AUDIO_MAX_SAMPLES;
                    audio_frac = 0;
                }
                if (samples > 0) {
                    int bytes = (int)(samples * 4u);
                    md_sound_generate(md_audio_buffer, (int)samples);
                    audsrv_wait_audio(bytes);
                    audsrv_play_audio((const char *)md_audio_buffer, bytes);
                }
            }
        }
        vdp_get_palette(md_clut);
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

        rmStartFrameNoClear();
        fbtex.Vram = 0;
        if (clut_dirty) {
            fbtex.VramClut = 0;
            clut_dirty = 0;
        }
        rmDrawPixmapRegion(&fbtex, 0, 0, 640, 480, 0, 0, width, height, gDefaultCol);

        if (diag_visible || (diag_frames > 0) || g_md.cpu.fault) {
            md_draw_diagnostics(rom_name, size, frame, width, height, fps_tenths);
            if (diag_frames > 0)
                diag_frames--;
        }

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
