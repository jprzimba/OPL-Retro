#include "include/opl.h"
#include "include/lang.h"
#include "include/gui.h"
#include "include/retrosupport.h"
#include "include/supportbase.h"
#include "include/textures.h"
#include "include/util.h"
#include "include/ioman.h"

#include <elf-loader.h>
#include <strings.h>
#include <sys/stat.h>

#include "include/config.h"

#define RETRO_MAX_EMU_ARGS 8
#define RETRO_EMU_ARG_LEN  (RETRO_GAME_PATH_MAX + 64)

typedef struct
{
    const char *folder;
    const char *extensions[3];
} retro_console_t;

static const retro_console_t retroConsoles[] = {
    {"megadrive", {".md", ".smd", NULL}},
};

#define RETRO_CONSOLE_COUNT (sizeof(retroConsoles) / sizeof(retroConsoles[0]))
#define RETRO_MAX_ROOTS     (MAX_BDM_DEVICES * 2)

static int retroForceUpdate = 1;
static int retroItemCount = 0;
static unsigned int retroDirSig = 0;
static retro_game_info_t *retroGames = NULL;

// forward declaration
static item_list_t retroGameList;

static void retroFreeList(void)
{
    if (retroGames != NULL) {
        free(retroGames);
        retroGames = NULL;
    }
    retroItemCount = 0;
}

static const char *retroMatchExtension(const char *name, const char *const *extensions)
{
    size_t nameLen = strlen(name);

    for (int i = 0; extensions[i] != NULL; i++) {
        size_t extLen = strlen(extensions[i]);
        if ((nameLen > extLen) && (strcasecmp(name + nameLen - extLen, extensions[i]) == 0))
            return extensions[i];
    }

    return NULL;
}

static int retroBuildRoots(char roots[][48], int maxRoots)
{
    int count = 0;

    for (int i = 0; (i < MAX_BDM_DEVICES) && ((count + 2) <= maxRoots); i++) {
        if (gBDMPrefix[0] != '\0') {
            size_t prefixLen = strlen(gBDMPrefix);
            int hasSeparator = (prefixLen > 0) && (gBDMPrefix[prefixLen - 1] == '/');

            snprintf(roots[count], 48, "mass%d:%s%s", i, gBDMPrefix, hasSeparator ? "" : "/");
            count++;
        }

        snprintf(roots[count], 48, "mass%d:", i);
        count++;
    }

    return count;
}

static unsigned int retroCalcDirSignature(void)
{
    char roots[RETRO_MAX_ROOTS][48];
    int rootCount = retroBuildRoots(roots, RETRO_MAX_ROOTS);
    unsigned int sig = 2166136261u;

    for (int i = 0; i < rootCount; i++) {
        for (int c = 0; c < (int)RETRO_CONSOLE_COUNT; c++) {
            char path[RETRO_GAME_PATH_MAX];
            struct stat st;
            unsigned int value = 0;

            snprintf(path, sizeof(path), "%sRETRO/%s", roots[i], retroConsoles[c].folder);
            if (stat(path, &st) == 0)
                value = ((unsigned int)st.st_mtime * 31u) ^ (unsigned int)st.st_size;

            sig ^= value + 0x9e3779b9u + (sig << 6) + (sig >> 2);
        }
    }

    return sig;
}

void retroInit(item_list_t *itemList)
{
    LOG("RETROSUPPORT Init\n");
    retroForceUpdate = 1;
    configGetInt(configGetByType(CONFIG_OPL), "retro_frames_delay", &retroGameList.delay);
    retroGameList.enabled = 1;
}

item_list_t *retroGetObject(int initOnly)
{
    if (initOnly && !retroGameList.enabled)
        return NULL;
    return &retroGameList;
}

static int retroNeedsUpdate(item_list_t *itemList)
{
    (void)itemList;

    if (retroForceUpdate) {
        retroForceUpdate = 0;
        return 1;
    }

    return (retroCalcDirSignature() != retroDirSig);
}

static void retroEnsureFolders(const char *root, const char *console)
{
    char path[RETRO_GAME_PATH_MAX];

    snprintf(path, sizeof(path), "%sRETRO", root);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), "%sRETRO/%s", root, console);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), "%score", root);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), "%score/%s", root, console);
    mkdir(path, 0777);
}

static int retroUpdateItemList(item_list_t *itemList)
{
    char roots[RETRO_MAX_ROOTS][48];
    int rootCount = retroBuildRoots(roots, RETRO_MAX_ROOTS);
    retro_game_info_t *newGames = NULL;
    int count = 0;
    int capacity = 0;
    int allocationFailed = 0;

    for (int r = 0; (r < rootCount) && !allocationFailed; r++) {
        for (int c = 0; (c < (int)RETRO_CONSOLE_COUNT) && !allocationFailed; c++) {
            const retro_console_t *console = &retroConsoles[c];
            char dirPath[RETRO_GAME_PATH_MAX];
            DIR *dir;

            retroEnsureFolders(roots[r], console->folder);
            snprintf(dirPath, sizeof(dirPath), "%sRETRO/%s", roots[r], console->folder);
            dir = opendir(dirPath);
            if (dir == NULL)
                continue;

            struct dirent *entry;
            while ((entry = readdir(dir)) != NULL) {
                if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                    continue;
                if (entry->d_type == DT_DIR)
                    continue;

                const char *extension = retroMatchExtension(entry->d_name, console->extensions);
                if (extension == NULL)
                    continue;

                const char *dot = strrchr(entry->d_name, '.');
                size_t nameLen = dot ? (size_t)(dot - entry->d_name) : strlen(entry->d_name);
                if (nameLen == 0)
                    continue;
                if (nameLen > RETRO_GAME_NAME_MAX)
                    nameLen = RETRO_GAME_NAME_MAX;

                if (count == capacity) {
                    int newCapacity = capacity ? (capacity * 2) : 32;
                    retro_game_info_t *tmp = realloc(newGames, newCapacity * sizeof(retro_game_info_t));
                    if (tmp == NULL) {
                        LOG("RETROSUPPORT unable to allocate memory.\n");
                        allocationFailed = 1;
                        break;
                    }
                    newGames = tmp;
                    capacity = newCapacity;
                }

                retro_game_info_t *game = &newGames[count];
                struct stat st;

                memset(game, 0, sizeof(retro_game_info_t));
                snprintf(game->rootPrefix, sizeof(game->rootPrefix), "%s", roots[r]);
                snprintf(game->console, sizeof(game->console), "%s", console->folder);
                memcpy(game->name, entry->d_name, nameLen);
                game->name[nameLen] = '\0';
                snprintf(game->startup, sizeof(game->startup), "%s/%s", game->console, game->name);
                snprintf(game->path, sizeof(game->path), "%s/%s", dirPath, entry->d_name);
                snprintf(game->extension, sizeof(game->extension), "%s", &extension[1]);

                if (stat(game->path, &st) == 0)
                    game->size = (u32)st.st_size;

                count++;
            }

            closedir(dir);
        }
    }

    if (allocationFailed) {
        free(newGames);
        newGames = NULL;
        count = 0;
    }

    retroFreeList();
    retroGames = newGames;
    retroItemCount = count;
    retroDirSig = retroCalcDirSignature();

    (void)itemList;
    LOG("RETROSUPPORT %d games loaded\n", retroItemCount);

    return retroItemCount;
}

static int retroGetItemCount(item_list_t *itemList)
{
    (void)itemList;
    return retroItemCount;
}

static char *retroGetItemName(item_list_t *itemList, int id)
{
    (void)itemList;
    return retroGames[id].name;
}

static int retroGetItemNameLength(item_list_t *itemList, int id)
{
    (void)itemList;
    (void)id;
    return RETRO_GAME_NAME_MAX + 1;
}

static char *retroGetItemStartup(item_list_t *itemList, int id)
{
    (void)itemList;
    return retroGames[id].startup;
}

static void retroDeleteItem(item_list_t *itemList, int id)
{
    (void)itemList;
    if ((id < 0) || (id >= retroItemCount))
        return;

    unlink(retroGames[id].path);
    retroForceUpdate = 1;
}

static void retroRenameItem(item_list_t *itemList, int id, char *newName)
{
    char newPath[RETRO_GAME_PATH_MAX];
    int result;

    (void)itemList;
    if ((id < 0) || (id >= retroItemCount) || (newName == NULL) || (newName[0] == '\0'))
        return;

    retro_game_info_t *game = &retroGames[id];
    snprintf(newPath, sizeof(newPath), "%sRETRO/%s/%s.%s", game->rootPrefix, game->console, newName, game->extension);
    result = rename(game->path, newPath);
    if (result == 0)
        LOG("RETROSUPPORT Renamed '%s' to '%s'\n", game->path, newPath);
    else
        LOG("RETROSUPPORT Failed to rename '%s' to '%s'\n", game->path, newPath);

    retroForceUpdate = 1;
}

static int retroFindEmulatorInRoot(const char *root, const char *console, char *emulatorPath, size_t emulatorPathSize, char *argsTemplate, size_t argsTemplateSize)
{
    char coreDir[RETRO_GAME_PATH_MAX];
    char cfgPath[RETRO_GAME_PATH_MAX];
    int fd;

    snprintf(coreDir, sizeof(coreDir), "%score/%s", root, console);
    snprintf(cfgPath, sizeof(cfgPath), "%s/emulator.cfg", coreDir);

    // Optional configuration file: core/<console>/emulator.cfg
    // Supported keys: elf=<file or full path> and args=<argument template>
    fd = open(cfgPath, O_RDONLY);
    if (fd >= 0) {
        close(fd);
        config_set_t *cfg = configAlloc(0, NULL, cfgPath);
        if (cfg != NULL) {
            const char *elfPath = NULL;
            const char *args = NULL;

            configRead(cfg);
            if ((configGetStr(cfg, "elf", &elfPath) != 0) && (elfPath != NULL) && (elfPath[0] != '\0')) {
                if (strchr(elfPath, ':') != NULL)
                    snprintf(emulatorPath, emulatorPathSize, "%s", elfPath);
                else if (elfPath[0] == '/')
                    snprintf(emulatorPath, emulatorPathSize, "%s/%s", coreDir, elfPath + 1);
                else if (elfPath[0] == '\\')
                    snprintf(emulatorPath, emulatorPathSize, "%s/%s", coreDir, elfPath + 1);
                else
                    snprintf(emulatorPath, emulatorPathSize, "%s/%s", coreDir, elfPath);

                fd = open(emulatorPath, O_RDONLY);
                if (fd >= 0) {
                    close(fd);
                    if ((configGetStr(cfg, "args", &args) == 0) || (args == NULL) || (args[0] == '\0'))
                        snprintf(argsTemplate, argsTemplateSize, "\"%%ROM%%\"");
                    else
                        snprintf(argsTemplate, argsTemplateSize, "%s", args);
                    configFree(cfg);
                    return 1;
                }
                emulatorPath[0] = '\0';
            }

            if ((configGetStr(cfg, "args", &args) != 0) && (args != NULL) && (args[0] != '\0'))
                snprintf(argsTemplate, argsTemplateSize, "%s", args);

            configFree(cfg);
        }
    }

    DIR *dir = opendir(coreDir);
    if (dir == NULL)
        return 0;

    char bestName[128] = "";
    int bestRank = 1000;
    char consoleElf[64];

    snprintf(consoleElf, sizeof(consoleElf), "%s", console);
    if (strlen(consoleElf) + 4 < sizeof(consoleElf))
        strcat(consoleElf, ".elf");

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        size_t nameLen;
        int rank;

        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        if (entry->d_type == DT_DIR)
            continue;

        nameLen = strlen(entry->d_name);
        if ((nameLen <= 4) || (strcasecmp(entry->d_name + nameLen - 4, ".elf") != 0))
            continue;

        if (strcasecmp(entry->d_name, "emulator.elf") == 0)
            rank = 0;
        else if (strcasecmp(entry->d_name, consoleElf) == 0)
            rank = 1;
        else if (strcasecmp(entry->d_name, "boot.elf") == 0)
            rank = 2;
        else if (strcasecmp(entry->d_name, "pgen.elf") == 0)
            rank = 3;
        else if (strcasecmp(entry->d_name, "picodrive.elf") == 0)
            rank = 4;
        else if (strcasecmp(entry->d_name, "genesis.elf") == 0)
            rank = 5;
        else if (strcasecmp(entry->d_name, "retroarch.elf") == 0)
            rank = 6;
        else
            rank = 100;

        if (rank < bestRank) {
            bestRank = rank;
            snprintf(bestName, sizeof(bestName), "%s", entry->d_name);
            if (rank == 0)
                break;
        }
    }

    closedir(dir);

    if (bestName[0] == '\0')
        return 0;

    snprintf(emulatorPath, emulatorPathSize, "%s/%s", coreDir, bestName);
    return 1;
}

static int retroFindEmulator(const retro_game_info_t *game, char *emulatorPath, size_t emulatorPathSize, char *argsTemplate, size_t argsTemplateSize)
{
    char roots[RETRO_MAX_ROOTS][48];
    int rootCount;
    char devicePrefix[6];

    snprintf(argsTemplate, argsTemplateSize, "\"%%ROM%%\"");

    // First try the same directory root where the ROM was found.
    if (retroFindEmulatorInRoot(game->rootPrefix, game->console, emulatorPath, emulatorPathSize, argsTemplate, argsTemplateSize))
        return 1;

    // Then try the alternate root (with/without USB prefix) on the same mass device.
    if (strlen(game->rootPrefix) >= 6) {
        memcpy(devicePrefix, game->rootPrefix, 5);
        devicePrefix[5] = '\0';
        rootCount = retroBuildRoots(roots, RETRO_MAX_ROOTS);
        for (int i = 0; i < rootCount; i++) {
            if (strncmp(roots[i], devicePrefix, 5) != 0)
                continue;
            if (!strcmp(roots[i], game->rootPrefix))
                continue;
            if (retroFindEmulatorInRoot(roots[i], game->console, emulatorPath, emulatorPathSize, argsTemplate, argsTemplateSize))
                return 1;
        }
    }

    return 0;
}

static void retroExpandRomPlaceholder(const char *source, const char *romPath, char *dest, size_t destSize)
{
    const char *placeholder = "%ROM%";
    size_t placeholderLen = strlen(placeholder);
    size_t out = 0;

    while ((*source != '\0') && ((out + 1) < destSize)) {
        if (strncmp(source, placeholder, placeholderLen) == 0) {
            for (const char *p = romPath; (*p != '\0') && ((out + 1) < destSize); p++)
                dest[out++] = *p;
            source += placeholderLen;
        } else {
            dest[out++] = *source++;
        }
    }

    dest[out] = '\0';
}

static int retroBuildEmulatorArgs(const char *argsTemplate, const char *romPath, char *storage, char **argv, int maxArgs)
{
    char expanded[512];
    int argc = 0;
    const char *p;

    retroExpandRomPlaceholder(argsTemplate, romPath, expanded, sizeof(expanded));
    p = expanded;

    while ((*p != '\0') && (argc < maxArgs)) {
        char quote = '\0';
        size_t len = 0;
        char *out = storage + (argc * RETRO_EMU_ARG_LEN);

        while ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n'))
            p++;
        if (*p == '\0')
            break;

        if ((*p == '"') || (*p == '\'')) {
            quote = *p;
            p++;
        }

        while (*p != '\0') {
            if (quote != '\0') {
                if (*p == quote) {
                    p++;
                    break;
                }
            } else if ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n')) {
                break;
            }

            if (len < (RETRO_EMU_ARG_LEN - 1))
                out[len++] = *p;
            p++;
        }
        out[len] = '\0';

        if (len > 0) {
            argv[argc] = out;
            argc++;
        }
    }

    return argc;
}

static int retroRootToDeviceMode(const char *rootPrefix)
{
    if ((strlen(rootPrefix) >= 6) && (strncmp(rootPrefix, "mass", 4) == 0) && (rootPrefix[4] >= '0') && (rootPrefix[4] <= '4'))
        return rootPrefix[4] - '0';

    return RETRO_MODE;
}

static void retroLaunchItem(item_list_t *itemList, int id, config_set_t *configSet)
{
    char romPath[RETRO_GAME_PATH_MAX];
    char emulatorPath[RETRO_GAME_PATH_MAX];
    char argsTemplate[256];
    char partition[128];
    char *argv[RETRO_MAX_EMU_ARGS];
    static char argStorage[RETRO_MAX_EMU_ARGS][RETRO_EMU_ARG_LEN];
    int argc, fd, mode;
    char *lastPlayedStartup = NULL;
    char lastPlayedBuf[RETRO_GAME_STARTUP_MAX + 1];

    (void)itemList;
    (void)configSet;

    if ((id < 0) || (id >= retroItemCount))
        return;

    retro_game_info_t *game = &retroGames[id];
    snprintf(romPath, sizeof(romPath), "%s", game->path);
    snprintf(lastPlayedBuf, sizeof(lastPlayedBuf), "%s", game->startup);
    lastPlayedStartup = lastPlayedBuf;
    mode = retroRootToDeviceMode(game->rootPrefix);

    if (!retroFindEmulator(game, emulatorPath, sizeof(emulatorPath), argsTemplate, sizeof(argsTemplate))) {
        char error[256];
        snprintf(error, sizeof(error), _l(_STR_RETRO_EMULATOR_NOT_FOUND), game->console);
        guiMsgBox(error, 0, NULL);
        return;
    }

    fd = open(romPath, O_RDONLY);
    if (fd < 0) {
        guiMsgBox(_l(_STR_ERR_FILE_INVALID), 0, NULL);
        return;
    }
    close(fd);

    fd = open(emulatorPath, O_RDONLY);
    if (fd < 0) {
        char error[256];
        snprintf(error, sizeof(error), _l(_STR_RETRO_EMULATOR_NOT_FOUND), game->console);
        guiMsgBox(error, 0, NULL);
        return;
    }
    close(fd);

    argc = retroBuildEmulatorArgs(argsTemplate, romPath, &argStorage[0][0], argv, RETRO_MAX_EMU_ARGS);

    strcpy(partition, "");
    if (mode == HDD_MODE)
        snprintf(partition, sizeof(partition), "%s:", gOPLPart);

    LOG("RETROSUPPORT Launching emulator '%s' with ROM '%s' (%d args)\n", emulatorPath, romPath, argc);
    for (int i = 0; i < argc; i++)
        LOG("RETROSUPPORT argv[%d] = '%s'\n", i + 1, argv[i]);

    if (gRememberLastPlayed) {
        configSetStr(configGetByType(CONFIG_LAST), "last_played", lastPlayedStartup);
        saveConfig(CONFIG_LAST, 0);
    }

    deinit(UNMOUNT_EXCEPTION, mode);
    LoadELFFromFileWithPartitionNoReset(emulatorPath, partition, argc, argv);
}

static config_set_t *retroGetConfig(item_list_t *itemList, int id)
{
    char path[RETRO_GAME_PATH_MAX];
    char size[32];
    retro_game_info_t *game;

    (void)itemList;
    game = &retroGames[id];

    snprintf(path, sizeof(path), "%sCFG/%s_%s.cfg", game->rootPrefix, game->console, game->name);
    config_set_t *config = configAlloc(0, NULL, path);
    configRead(config);

    configSetStr(config, CONFIG_ITEM_NAME, game->name);
    configSetStr(config, CONFIG_ITEM_LONGNAME, game->name);
    configSetStr(config, CONFIG_ITEM_STARTUP, game->startup);
    configSetStr(config, CONFIG_ITEM_MEDIA, "APP");
    configSetStr(config, CONFIG_ITEM_FORMAT, "RETRO");
    snprintf(size, sizeof(size), "%.2f", game->size / 1048576.0f);
    configSetStr(config, CONFIG_ITEM_SIZE, size);

    return config;
}

static void retroSplitStartup(const char *value, char *console, size_t consoleSize, char *name, size_t nameSize)
{
    const char *separator = strchr(value, '/');

    if (separator != NULL) {
        size_t consoleLen = (size_t)(separator - value);
        if (consoleLen >= consoleSize)
            consoleLen = consoleSize - 1;
        memcpy(console, value, consoleLen);
        console[consoleLen] = '\0';
        snprintf(name, nameSize, "%s", separator + 1);
    } else {
        snprintf(console, consoleSize, "%s", retroConsoles[0].folder);
        snprintf(name, nameSize, "%s", value);
    }
}

static int retroGetImage(item_list_t *itemList, char *folder, int isRelative, char *value, char *suffix, GSTEXTURE *resultTex, short psm)
{
    char console[RETRO_CONSOLE_NAME_MAX + 1];
    char name[RETRO_GAME_NAME_MAX + 1];
    char path[RETRO_GAME_PATH_MAX];
    char roots[RETRO_MAX_ROOTS][48];
    int rootCount;
    int cover = (suffix == NULL) || (strcmp(suffix, "COV") == 0);

    (void)itemList;
    (void)isRelative;
    (void)psm;

    if (strcmp(folder, "ART") != 0)
        return -1;

    retroSplitStartup(value, console, sizeof(console), name, sizeof(name));

    // Prefer the device where the game was found.
    for (int i = 0; i < retroItemCount; i++) {
        if (strcmp(retroGames[i].startup, value) == 0) {
            if (cover)
                snprintf(path, sizeof(path), "%sART/%s/%s", retroGames[i].rootPrefix, console, name);
            else
                snprintf(path, sizeof(path), "%sART/%s/%s_%s", retroGames[i].rootPrefix, console, name, suffix);

            if (texDiscoverLoad(resultTex, path, -1) >= 0)
                return 0;
            break;
        }
    }

    rootCount = retroBuildRoots(roots, RETRO_MAX_ROOTS);
    for (int i = 0; i < rootCount; i++) {
        if (cover)
            snprintf(path, sizeof(path), "%sART/%s/%s", roots[i], console, name);
        else
            snprintf(path, sizeof(path), "%sART/%s/%s_%s", roots[i], console, name, suffix);

        if (texDiscoverLoad(resultTex, path, -1) >= 0)
            return 0;
    }

    return -1;
}

static void retroCleanUp(item_list_t *itemList, int exception)
{
    (void)itemList;
    (void)exception;

    LOG("RETROSUPPORT CleanUp\n");
    retroFreeList();
}

static void retroShutdown(item_list_t *itemList)
{
    (void)itemList;

    LOG("RETROSUPPORT Shutdown\n");
    retroFreeList();
}

static int retroGetTextId(item_list_t *itemList)
{
    (void)itemList;
    return _STR_RETRO;
}

static int retroGetIconId(item_list_t *itemList)
{
    (void)itemList;
    return RETRO_ICON;
}

static item_list_t retroGameList = {
    RETRO_MODE, -1, 0, MODE_FLAG_NO_COMPAT | MODE_FLAG_NO_UPDATE, MENU_MIN_INACTIVE_FRAMES, RETRO_MODE_UPDATE_DELAY,
    NULL, NULL, &retroGetTextId, NULL, &retroInit, &retroNeedsUpdate, &retroUpdateItemList,
    &retroGetItemCount, NULL, &retroGetItemName, &retroGetItemNameLength, &retroGetItemStartup, &retroDeleteItem, &retroRenameItem,
    &retroLaunchItem, &retroGetConfig, &retroGetImage, &retroCleanUp, &retroShutdown, NULL, &retroGetIconId};
