#ifndef OPL_MAME_H
#define OPL_MAME_H

/* Runs a MAME ROM set inside the OPL process using OPL's pad/renderman. */
int mame_run(const char* rom_path);

/* Returns a human-readable description of the last load/init error. */
const char* mame_get_error(void);

#endif
