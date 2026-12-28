#ifndef OPL_MEGADRIVE_H
#define OPL_MEGADRIVE_H

/* Runs a Mega Drive ROM inside the OPL process using OPL's pad/renderman. */
int megadrive_run(const char* rom_path);

/* Returns a human-readable description of the last load/init error. */
const char* megadrive_get_error(void);

#endif
