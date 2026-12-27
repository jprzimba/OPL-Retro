#include "include/opl.h"
#include "include/renderman.h"
#include "include/pad.h"
#include "include/util.h"
#include "include/debug.h"
#include "include/lang.h"
#include "include/ioman.h"

#include "md.h"
#include "megadrive.h"

#define MD_FB_TEX_WIDTH  512
#define MD_FB_TEX_HEIGHT 256

static uint16_t md_framebuffer[MD_FB_TEX_WIDTH * MD_FB_TEX_HEIGHT];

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
    if (getKeyPressed(KEY_SQUARE) || getKeyPressed(KEY_L2))
        pad |= 1u << 4; // A
    if (getKeyPressed(KEY_CROSS) || getKeyPressed(KEY_L1))
        pad |= 1u << 5; // B
    if (getKeyPressed(KEY_CIRCLE) || getKeyPressed(KEY_R1))
        pad |= 1u << 6; // C
    if (getKeyPressed(KEY_START))
        pad |= 1u << 7;
    if (getKeyPressed(KEY_TRIANGLE) || getKeyPressed(KEY_R2))
        pad |= 1u << 8; // extra face button mapped to X/Y/Z later

    g_md.pad1 = pad;
}

int megadrive_run(const char *rom_path)
{
    int fd, size, result = 0;
    uint8_t *rom = NULL;
    GSTEXTURE fbtex;

    LOG("MEGADRIVE: Loading ROM '%s'\n", rom_path);
    fd = open(rom_path, O_RDONLY);
    if (fd < 0)
        return -1;

    size = getFileSize(fd);
    if ((size <= 0) || (size > MD_MAX_ROM_SIZE)) {
        close(fd);
        return -2;
    }

    rom = (uint8_t *)malloc((size_t)size);
    if (rom == NULL) {
        close(fd);
        return -3;
    }

    if (read(fd, rom, size) != size) {
        close(fd);
        free(rom);
        return -4;
    }
    close(fd);

    g_md.rom = rom;
    g_md.rom_size = (uint32_t)size;
    g_md.rom_mask = ((size & (size - 1)) == 0) ? (uint32_t)(size - 1) : 0;
    md_machine_reset();

    memset(md_framebuffer, 0, sizeof(md_framebuffer));

    memset(&fbtex, 0, sizeof(fbtex));
    fbtex.Width = MD_FB_TEX_WIDTH;
    fbtex.Height = MD_FB_TEX_HEIGHT;
    fbtex.PSM = GS_PSM_CT16;
    fbtex.ClutPSM = 0;
    fbtex.TBW = 0;
    fbtex.Mem = (u32 *)md_framebuffer;
    fbtex.Clut = NULL;
    fbtex.Vram = 0;
    fbtex.VramClut = 0;
    fbtex.Filter = GS_FILTER_LINEAR;
    fbtex.ClutStorageMode = GS_CLUT_STORAGE_CSM1;
    fbtex.Delayed = 1;

    while (1) {
        int width, height;

        readPads();

        if (getKeyPressed(KEY_START) && getKeyPressed(KEY_SELECT))
            break;

        md_update_input();
        md_run_frame(md_framebuffer, MD_FB_TEX_WIDTH);

        width = vdp_get_width();
        height = vdp_get_height();

        rmStartFrame();
        rmInvalidateTexture(&fbtex);
        rmDrawPixmapRegion(&fbtex, 0, 0, 640, 480, 0, 0, width, height, gDefaultCol);
        rmEndFrame();
    }

    g_md.rom = NULL;
    g_md.rom_size = 0;
    g_md.rom_mask = 0;
    free(rom);

    LOG("MEGADRIVE: Exiting ROM\n");
    return result;
}
