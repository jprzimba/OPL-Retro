#ifndef __RETRO_SUPPORT_H
#define __RETRO_SUPPORT_H

#include "include/iosupport.h"

#define RETRO_MODE_UPDATE_DELAY 240

#define RETRO_CONSOLE_NAME_MAX 16
#define RETRO_GAME_NAME_MAX 128
#define RETRO_GAME_STARTUP_MAX (RETRO_CONSOLE_NAME_MAX + 1 + RETRO_GAME_NAME_MAX)
#define RETRO_GAME_PATH_MAX 256

typedef struct
{
	char rootPrefix[48];
	char console[RETRO_CONSOLE_NAME_MAX + 1];
	char name[RETRO_GAME_NAME_MAX + 1];
	char displayName[RETRO_GAME_NAME_MAX + 1];
	char startup[RETRO_GAME_STARTUP_MAX + 1];
	char path[RETRO_GAME_PATH_MAX + 1];
	char extension[8];
	u32 size;
} retro_game_info_t;

void retroInit(item_list_t* itemList);
item_list_t* retroGetObject(int initOnly);

#endif
