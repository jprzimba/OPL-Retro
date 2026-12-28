#ifndef OPL_MAME_QSOUND_H
#define OPL_MAME_QSOUND_H

#include <stdint.h>

enum {
	QS_STATE_BOOT = 0x000,
	QS_STATE_INIT1 = 0x288,
	QS_STATE_INIT2 = 0x61a,
	QS_STATE_REFRESH1 = 0x039,
	QS_STATE_REFRESH2 = 0x04f,
	QS_STATE_NORMAL1 = 0x314,
	QS_STATE_NORMAL2 = 0x6b2
};

typedef struct QSoundVoice {
	uint16_t bank;
	int16_t addr;
	uint16_t phase;
	uint16_t rate;
	int16_t loop_len;
	int16_t end_addr;
	int16_t volume;
	int16_t echo;
} QSoundVoice;

typedef struct QSoundAdpcm {
	uint16_t start_addr;
	uint16_t end_addr;
	uint16_t bank;
	int16_t volume;
	uint16_t flag;
	int16_t cur_vol;
	int16_t step_size;
	uint16_t cur_addr;
} QSoundAdpcm;

typedef struct QSoundFir {
	int tap_count;
	int delay_pos;
	uint16_t table_pos;
	int32_t taps[95];
	int16_t delay_line[190];
} QSoundFir;

typedef struct QSoundDelay {
	int16_t delay;
	int16_t volume;
	int16_t write_pos;
	int16_t read_pos;
	int16_t delay_line[51];
} QSoundDelay;

typedef struct QSoundEcho {
	uint16_t end_pos;
	int16_t feedback;
	int16_t length;
	int16_t last_sample;
	int16_t delay_line[1024];
	int16_t delay_pos;
} QSoundEcho;

typedef struct QSound {
	const uint8_t* rom_data;
	uint32_t rom_mask;

	uint16_t data_latch;
	int16_t out[2];

	QSoundVoice voice[16];
	QSoundAdpcm adpcm[3];
	uint16_t voice_pan[19];
	int16_t voice_output[19];
	int16_t pan_dry_l[19];
	int16_t pan_wet_l[19];
	int16_t pan_dry_r[19];
	int16_t pan_wet_r[19];

	QSoundEcho echo;
	QSoundFir filter[2];
	QSoundFir alt_filter[2];
	QSoundDelay wet[2];
	QSoundDelay dry[2];

	uint16_t state;
	uint16_t next_state;
	uint16_t delay_update;
	int state_counter;
	int ready_flag;
	uint16_t* register_map[256];
} QSound;

void qsound_init(QSound* q, const uint8_t* sample_rom, uint32_t sample_rom_size);
void qsound_reset(QSound* q);
uint8_t qsound_read(QSound* q);
void qsound_write(QSound* q, uint8_t offset, uint8_t data);
void qsound_update_sample(QSound* q);

#endif
