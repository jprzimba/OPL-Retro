#include "include/opl.h"
#include "include/lang.h"
#include "include/gui.h"
#include "include/retrosupport.h"
#include "include/supportbase.h"
#include "include/textures.h"
#include "include/util.h"
#include "include/ioman.h"
#include "core/megadrive/megadrive.h"

#include <strings.h>
#include <sys/stat.h>

#include "include/config.h"

typedef struct
{
    const char *folder;
    const char *extensions[8];
} retro_console_t;

static const retro_console_t retroConsoles[] = {
    {"megadrive", {".bin", ".md", ".smd", ".zip", ".rar", ".7z", NULL}},
};

#define RETRO_CONSOLE_COUNT (sizeof(retroConsoles) / sizeof(retroConsoles[0]))
#define RETRO_MAX_ROOTS     (MAX_BDM_DEVICES * 2)

static int retroForceUpdate = 1;
static int retroItemCount = 0;
static int retroGameCount = 0;
static int retroSelectedConsole = -1;
static unsigned int retroDirSig = 0;
static char retroActiveRoots[RETRO_MAX_ROOTS][48];
static int retroActiveRootCount = 0;
static retro_game_info_t *retroGames = NULL;

// forward declaration
static item_list_t retroGameList;

static void retroFreeList(void)
{
    if (retroGames != NULL) {
        free(retroGames);
        retroGames = NULL;
    }
    retroGameCount = 0;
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

    if (retroActiveRootCount > 0) {
        rootCount = retroActiveRootCount;
        for (int i = 0; i < rootCount; i++)
            snprintf(roots[i], sizeof(roots[i]), "%s", retroActiveRoots[i]);
    }

    for (int i = 0; i < rootCount; i++) {
        int c0 = (retroSelectedConsole >= 0) ? retroSelectedConsole : 0;
        int c1 = (retroSelectedConsole >= 0) ? (retroSelectedConsole + 1) : (int)RETRO_CONSOLE_COUNT;

        for (int c = c0; c < c1; c++) {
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
    retroSelectedConsole = -1;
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

    if (retroSelectedConsole < 0)
        return 0;

    return (retroCalcDirSignature() != retroDirSig);
}

static void retroEnsureFolders(const char *root, const char *console)
{
    char path[RETRO_GAME_PATH_MAX];

    snprintf(path, sizeof(path), "%sRETRO", root);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), "%sRETRO/%s", root, console);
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

    (void)itemList;

    if (retroSelectedConsole < 0) {
        retroItemCount = (int)RETRO_CONSOLE_COUNT;
        retroDirSig = 0;
        LOG("RETROSUPPORT %d consoles loaded\n", retroItemCount);
        return retroItemCount;
    }

    retroActiveRootCount = 0;
    for (int r = 0; (r < rootCount) && !allocationFailed; r++) {
        for (int c = retroSelectedConsole; (c == retroSelectedConsole) && !allocationFailed; c++) {
            const retro_console_t *console = &retroConsoles[c];
            char dirPath[RETRO_GAME_PATH_MAX];
            DIR *dir;

            snprintf(dirPath, sizeof(dirPath), "%sRETRO/%s", roots[r], console->folder);
            dir = opendir(dirPath);
            if (dir == NULL) {
                retroEnsureFolders(roots[r], console->folder);
                dir = opendir(dirPath);
                if (dir == NULL)
                    continue;
            }
            if (retroActiveRootCount < RETRO_MAX_ROOTS)
                snprintf(retroActiveRoots[retroActiveRootCount++], 48, "%s", roots[r]);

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

                memset(game, 0, sizeof(retro_game_info_t));
                snprintf(game->rootPrefix, sizeof(game->rootPrefix), "%s", roots[r]);
                snprintf(game->console, sizeof(game->console), "%s", console->folder);
                memcpy(game->name, entry->d_name, nameLen);
                game->name[nameLen] = '\0';
                snprintf(game->startup, sizeof(game->startup), "%s/%s", game->console, game->name);
                snprintf(game->path, sizeof(game->path), "%s/%s", dirPath, entry->d_name);
                snprintf(game->extension, sizeof(game->extension), "%s", &extension[1]);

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
    retroGameCount = count;
    retroItemCount = count;
    retroDirSig = retroCalcDirSignature();

    LOG("RETROSUPPORT %d games loaded for %s\n", retroItemCount, retroConsoles[retroSelectedConsole].folder);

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
    if (retroSelectedConsole < 0)
        return (char *)retroConsoles[id].folder;
    return retroGames[id].name;
}

static int retroGetItemNameLength(item_list_t *itemList, int id)
{
    (void)itemList;
    (void)id;
    if (retroSelectedConsole < 0)
        return RETRO_CONSOLE_NAME_MAX + 1;
    return RETRO_GAME_NAME_MAX + 1;
}

static char *retroGetItemStartup(item_list_t *itemList, int id)
{
    (void)itemList;
    if (retroSelectedConsole < 0)
        return (char *)retroConsoles[id].folder;
    return retroGames[id].startup;
}

static void retroDeleteItem(item_list_t *itemList, int id)
{
    (void)itemList;
    if ((retroSelectedConsole < 0) || (id < 0) || (id >= retroGameCount))
        return;

    unlink(retroGames[id].path);
    retroForceUpdate = 1;
}

static void retroRenameItem(item_list_t *itemList, int id, char *newName)
{
    char newPath[RETRO_GAME_PATH_MAX];
    int result;

    (void)itemList;
    if ((retroSelectedConsole < 0) || (id < 0) || (id >= retroGameCount) || (newName == NULL) || (newName[0] == '\0'))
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

static void retroLaunchItem(item_list_t *itemList, int id, config_set_t *configSet)
{
    char romPath[RETRO_GAME_PATH_MAX];
    char lastPlayedBuf[RETRO_GAME_STARTUP_MAX + 1];
    int result;

    (void)configSet;

    if (retroSelectedConsole < 0) {
        if ((id < 0) || (id >= (int)RETRO_CONSOLE_COUNT))
            return;
        retroSelectedConsole = id;
        retroForceUpdate = 1;
        ioPutRequest(IO_MENU_UPDATE_DEFFERED, &itemList->mode);
        return;
    }

    if ((id < 0) || (id >= retroGameCount))
        return;

    snprintf(romPath, sizeof(romPath), "%s", retroGames[id].path);
    snprintf(lastPlayedBuf, sizeof(lastPlayedBuf), "%s", retroGames[id].startup);

    LOG("RETROSUPPORT Launching built-in Mega Drive emulator with ROM '%s'\n", romPath);

    if (gRememberLastPlayed) {
        configSetStr(configGetByType(CONFIG_LAST), "last_played", lastPlayedBuf);
        saveConfig(CONFIG_LAST, 0);
    }

    result = megadrive_run(romPath);
    if (result < 0) {
        const char *error = megadrive_get_error();
        guiMsgBox((error != NULL && error[0] != '\0') ? error : _l(_STR_RETRO_ROM_ERROR), 0, NULL);
    }
}

static config_set_t *retroGetConfig(item_list_t *itemList, int id)
{
    char path[RETRO_GAME_PATH_MAX];
    char size[32];
    retro_game_info_t *game;

    if (retroSelectedConsole < 0) {
        const char *folder = (id >= 0 && id < (int)RETRO_CONSOLE_COUNT) ? retroConsoles[id].folder : "";
        char roots[RETRO_MAX_ROOTS][48];
        int rootCount = retroBuildRoots(roots, RETRO_MAX_ROOTS);
        const char *rootPrefix = rootCount > 0 ? roots[0] : "";

        snprintf(path, sizeof(path), "%sCFG/retro_%s.cfg", rootPrefix, folder);
        config_set_t *config = configAlloc(0, NULL, path);
        configRead(config);
        configSetStr(config, CONFIG_ITEM_NAME, folder);
        configSetStr(config, CONFIG_ITEM_LONGNAME, folder);
        configSetStr(config, CONFIG_ITEM_STARTUP, folder);
        configSetStr(config, CONFIG_ITEM_MEDIA, "APP");
        configSetStr(config, CONFIG_ITEM_FORMAT, "RETRO");
        configSetStr(config, CONFIG_ITEM_SIZE, "");
        return config;
    }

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
    if (game->size == 0) {
        struct stat st;

        if (stat(game->path, &st) == 0)
            game->size = (u32)st.st_size;
    }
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

    if ((retroSelectedConsole < 0) || (strcmp(folder, "ART") != 0))
        return -1;

    retroSplitStartup(value, console, sizeof(console), name, sizeof(name));

    // Prefer the device where the game was found.
    for (int i = 0; i < retroGameCount; i++) {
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
    retroSelectedConsole = -1;
    retroActiveRootCount = 0;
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

static int retroBack(item_list_t *itemList)
{
    if (retroSelectedConsole < 0)
        return 0;
    retroSelectedConsole = -1;
    retroForceUpdate = 1;
    ioPutRequest(IO_MENU_UPDATE_DEFFERED, &itemList->mode);
    return 1;
}

static item_list_t retroGameList = {
    RETRO_MODE, -1, 0, MODE_FLAG_NO_COMPAT | MODE_FLAG_NO_UPDATE, MENU_MIN_INACTIVE_FRAMES, RETRO_MODE_UPDATE_DELAY,
    NULL, NULL, &retroGetTextId, NULL, &retroInit, &retroNeedsUpdate, &retroUpdateItemList,
    &retroGetItemCount, NULL, &retroGetItemName, &retroGetItemNameLength, &retroGetItemStartup, &retroDeleteItem, &retroRenameItem,
    &retroLaunchItem, &retroGetConfig, &retroGetImage, &retroCleanUp, &retroShutdown, NULL, &retroGetIconId, &retroBack};
