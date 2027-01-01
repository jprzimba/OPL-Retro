#ifndef OPL_SNES_H
#define OPL_SNES_H

/* Runs a Super Nintendo / Super Famicom ROM inside the OPL process using OPL's pad/renderman. */
int snes_run(const char* rom_path);

/* Returns a human-readable description of the last load/init error. */
const char* snes_get_error(void);

#endif
