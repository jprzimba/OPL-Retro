#ifndef OPL_MAME_H
#define OPL_MAME_H

/* Runs a MAME ROM set inside the OPL process using OPL's pad/renderman. */
int mame_run(const char* rom_path);

/* Returns a human-readable description of the last load/init error. */
const char* mame_get_error(void);

/* Returns the display title for a supported MAME ROM set name, or NULL. */
const char* mame_get_game_title(const char* rom_name);

/* Identifies a supported MAME ROM set from the archive contents and returns its display title, or NULL. */
const char* mame_get_archive_title(const char* archive_path);

#endif
