#ifndef OPL_MEGADRIVE_SOUND_H
#define OPL_MEGADRIVE_SOUND_H

#include <stdint.h>

void md_sound_reset(void);
void md_sound_z80_reset(void);
void md_ym2612_write_port(uint8_t port, uint8_t value);
uint8_t md_ym2612_read_port(uint8_t port);
void md_psg_write(uint8_t value);
void md_sound_generate(int16_t* out, int frames);
void md_sound_begin_frame(void);
void md_sound_z80_early(void);
void md_sound_z80_vblank(void);

#endif
